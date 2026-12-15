/*
 * gc.c — FreeLang Hybrid GC
 *
 * 두 가지 GC 전략을 혼합:
 *
 * 1. Arena GC (요청 스코프 — 기존 유지)
 *    - HTTP 요청마다 arena 생성 → 완료 시 bulk free
 *    - STW 없음, 극도로 빠름
 *    - 단점: atom/global이 보유한 값은 요청 완료 후 dangling!
 *
 * 2. RC-Heap GC (atom 보유값 — 신규)
 *    - atom.data[0]이 가리키는 값은 반드시 heap에 있어야 함
 *    - fl_heap_copy(v): FLValue를 재귀적으로 malloc으로 복사
 *    - fl_heap_release(v): RC--, 0이면 재귀 free
 *    - swap!: 새값 heap_copy → 이전값 heap_release
 *
 * 왜 이 설계인가:
 *   - atom이 보유하는 값(예: fl-kv의 store 맵)은 요청 사이에 살아있어야 함
 *   - 기존 코드: atom.data[0] = arena 객체 → arena 리셋 후 dangling (UB!)
 *   - RC-Heap: atom 전용 heap 영역 → 명시적 생명주기 관리
 *   - 전체 GC (mark-sweep, tri-color)는 오버킬 — RC로 충분
 */

#define _GNU_SOURCE
#include "runtime.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>

/* ── Arena 구조 ────────────────────────────────────────
   단일 연결 리스트로 청크를 이어붙임
   청크 크기: 64KB (L2 캐시에 맞게)
*/
#define ARENA_CHUNK_SIZE (64 * 1024)

typedef struct ArenaChunk {
    struct ArenaChunk* next;
    size_t used;
    size_t cap;
    char   data[];    /* 유연 배열 */
} ArenaChunk;

typedef struct ArenaLease {
    struct ArenaLease* next;
    FLValue value;
} ArenaLease;

typedef struct LoopBlock {
    struct LoopBlock* next;
    struct LoopBlock* trace_next;
    size_t size;
    void (*dispose)(void*);
    bool marked;
    max_align_t data[];
} LoopBlock;

struct FLLoopGC {
    FLLoopGC* parent;
    LoopBlock* blocks;
    LoopBlock* last;
    size_t bytes;
    size_t count;
    size_t threshold;
};

struct Arena {
    ArenaChunk* head;       /* 현재 청크 */
    ArenaChunk* first;      /* 첫 청크 (재사용용) */
    size_t      total_alloc; /* 디버그: 총 할당량 */
    ArenaLease* leases;
    uint64_t epoch;
    LoopBlock* retained;
    size_t retained_bytes;
};

/* ── per-thread 아레나 ── */
static __thread Arena* g_arena = NULL;
static __thread FLLoopGC* g_loop_gc = NULL;
static _Atomic uint64_t arena_epoch = 1;

static void arena_free_block(LoopBlock* block) {
    if (block->dispose) block->dispose(block->data);
    free(block);
}

static void arena_release_extras(Arena* arena) {
    while (arena->leases) {
        ArenaLease* lease = arena->leases;
        arena->leases = lease->next;
        fl_heap_release(lease->value);
        free(lease);
    }
    while (arena->retained) {
        LoopBlock* block = arena->retained;
        arena->retained = block->next;
        arena_free_block(block);
    }
    arena->retained_bytes = 0;
}

void fl_heap_pin(FLValue value, uint64_t* observed_epoch) {
    if (value.tag < FL_STRING || !value.obj) return;
    /* Legacy callers without an arena have process-lifetime values. */
    uint64_t epoch = g_arena ? g_arena->epoch : UINT64_MAX;
    if (*observed_epoch == epoch) return;
    if (g_arena) {
        ArenaLease* lease = malloc(sizeof(*lease));
        if (!lease) abort();
        *lease = (ArenaLease){g_arena->leases, value};
        g_arena->leases = lease;
    }
    fl_heap_retain(value);
    *observed_epoch = epoch;
}

static ArenaChunk* arena_new_chunk(size_t min_size) {
    size_t cap = ARENA_CHUNK_SIZE;
    if (min_size > cap) cap = min_size;
    if (cap > SIZE_MAX - sizeof(ArenaChunk)) return NULL;
    ArenaChunk* c = malloc(sizeof(ArenaChunk) + cap);
    if (!c) return NULL;
    c->next = NULL;
    c->used = 0;
    c->cap  = cap;
    return c;
}

void fl_arena_begin(void) {
    if (!g_arena) g_arena = fl_arena_create();
    else fl_arena_end();
}

Arena* fl_arena_create(void) {
    Arena* arena = (Arena*)calloc(1, sizeof(Arena));
    if (!arena) return NULL;
    arena->head = arena_new_chunk(0);
    if (!arena->head) { free(arena); return NULL; }
    arena->first = arena->head;
    arena->epoch = atomic_fetch_add_explicit(&arena_epoch, 1, memory_order_relaxed);
    g_arena = arena;
    return arena;
}

void fl_arena_destroy(Arena* arena) {
    if (!arena) return;
    arena_release_extras(arena);
    ArenaChunk* c = arena->first;
    while (c) { ArenaChunk* next = c->next; free(c); c = next; }
    if (g_arena == arena) g_arena = NULL;
    free(arena);
}

void* fl_arena_alloc_managed(size_t size, void (*dispose)(void*)) {
    if (!g_arena) return calloc(1, size ? size : 1);
    if (size > SIZE_MAX - sizeof(LoopBlock)) return NULL;
    LoopBlock* block = calloc(1, sizeof(*block) + (size ? size : 1));
    if (!block) return NULL;
    block->size = size;
    block->dispose = dispose;
    if (g_loop_gc) {
        block->next = g_loop_gc->blocks;
        g_loop_gc->blocks = block;
        if (!g_loop_gc->last) g_loop_gc->last = block;
        g_loop_gc->bytes += sizeof(*block) + size;
        ++g_loop_gc->count;
    } else {
        block->next = g_arena->retained;
        g_arena->retained = block;
        g_arena->retained_bytes += sizeof(*block) + size;
    }
    return block->data;
}

void* fl_arena_alloc(size_t size) {
    if (g_loop_gc) return fl_arena_alloc_managed(size, NULL);
    if (!g_arena || !g_arena->head) return malloc(size);  /* 폴백 */

    /* 8바이트 정렬 */
    if (size > SIZE_MAX - 7) return NULL;
    size = (size + 7) & ~(size_t)7;

    ArenaChunk* c = g_arena->head;
    if (size <= c->cap - c->used) {
        void* ptr = c->data + c->used;
        c->used += size;
        g_arena->total_alloc += size;
        return ptr;
    }

    /* 새 청크 필요 */
    ArenaChunk** link = &c->next;
    while (*link && (*link)->cap < size) link = &(*link)->next;
    ArenaChunk* nc = *link;
    if (nc) *link = nc->next;
    else nc = arena_new_chunk(size);
    if (!nc) return malloc(size);  /* OOM 폴백 */

    /* Put the selected chunk immediately after the current one, so skipped
     * smaller chunks remain available for later allocations. */
    nc->next = c->next;
    c->next = nc;
    g_arena->head = nc;

    void* ptr = nc->data;
    nc->used = size;
    g_arena->total_alloc += size;
    return ptr;
}

void fl_arena_end(void) {
    /* 아레나 리셋만 (메모리 유지 — 다음 요청에 재사용) */
    if (!g_arena) return;
    arena_release_extras(g_arena);
    g_arena->epoch = atomic_fetch_add_explicit(&arena_epoch, 1, memory_order_relaxed);
    ArenaChunk* c = g_arena->first;
    while (c) { c->used = 0; c = c->next; }
    g_arena->head = g_arena->first;
}

/* Loop allocations are individually reclaimable. The roots are live C
 * values supplied by codegen. Scan aligned words in reachable allocations
 * for pointers, including interior pointers used by vector trees. A false
 * match keeps a block alive for one collection; no pointers are moved. */
#define LOOP_GC_MIN_BYTES (256 * 1024)

FLLoopGC* fl_loop_gc_begin(void) {
    /* A try/catch could longjmp past the scope epilogue. */
    if (!g_arena || fl_try_top) return NULL;
    FLLoopGC* scope = calloc(1, sizeof(*scope));
    if (!scope) return NULL;
    scope->parent = g_loop_gc;
    scope->threshold = LOOP_GC_MIN_BYTES;
    g_loop_gc = scope;
    return scope;
}

static int loop_block_order(const void* lhs, const void* rhs) {
    uintptr_t l = (uintptr_t)(*(LoopBlock* const*)lhs)->data;
    uintptr_t r = (uintptr_t)(*(LoopBlock* const*)rhs)->data;
    return (l > r) - (l < r);
}

static void loop_gc_mark(LoopBlock** index, size_t count, uintptr_t address,
                         LoopBlock** pending) {
    uintptr_t first = (uintptr_t)index[0]->data;
    const LoopBlock* last = index[count - 1];
    uintptr_t top = (uintptr_t)last->data;
    if (address < first || (address >= top && address - top >= last->size)) return;
    size_t low = 0;
    size_t high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if ((uintptr_t)index[mid]->data <= address) low = mid + 1;
        else high = mid;
    }
    if (!low) return;
    LoopBlock* block = index[low - 1];
    if (block->marked || address - (uintptr_t)block->data >= block->size) return;
    block->marked = true;
    block->trace_next = *pending;
    *pending = block;
}

static void loop_gc_collect(FLLoopGC* scope, FLValue* const* roots, size_t count) {
    if (!scope->count) return;
    LoopBlock** index = malloc(scope->count * sizeof(*index));
    if (!index) return; /* Retain everything if tracing cannot run. */
    size_t i = 0;
    for (LoopBlock* block = scope->blocks; block; block = block->next)
        index[i++] = block;
    qsort(index, scope->count, sizeof(*index), loop_block_order);

    LoopBlock* pending = NULL;
    for (size_t r = 0; r < count; ++r) {
        FLValue root = *roots[r];
        if (root.tag >= FL_STRING)
            loop_gc_mark(index, scope->count, (uintptr_t)root.obj, &pending);
    }
    while (pending) {
        LoopBlock* block = pending;
        pending = block->trace_next;
        for (size_t offset = 0; offset + sizeof(uintptr_t) <= block->size;
             offset += sizeof(uintptr_t)) {
            uintptr_t address;
            memcpy(&address, (const char*)block->data + offset, sizeof(address));
            loop_gc_mark(index, scope->count, address, &pending);
        }
    }
    free(index);

    LoopBlock** link = &scope->blocks;
    scope->last = NULL;
    while (*link) {
        LoopBlock* block = *link;
        if (block->marked) {
            block->marked = false;
            block->trace_next = NULL;
            scope->last = block;
            link = &block->next;
        } else {
            *link = block->next;
            scope->bytes -= sizeof(*block) + block->size;
            --scope->count;
            arena_free_block(block);
        }
    }
}

void fl_loop_gc_step(FLLoopGC* scope, FLValue* const* roots, size_t count) {
    if (!scope || scope->bytes < scope->threshold) return;
    loop_gc_collect(scope, roots, count);
    scope->threshold = scope->bytes > LOOP_GC_MIN_BYTES / 2
        ? (scope->bytes > SIZE_MAX / 2 ? SIZE_MAX : scope->bytes * 2)
        : LOOP_GC_MIN_BYTES;
}

static void loop_gc_promote(FLLoopGC* scope) {
    if (!scope->blocks) return;
    FLLoopGC* parent = scope->parent;
    if (parent) {
        scope->last->next = parent->blocks;
        parent->blocks = scope->blocks;
        if (!parent->last) parent->last = scope->last;
        parent->count += scope->count;
        parent->bytes += scope->bytes;
    } else {
        scope->last->next = g_arena->retained;
        g_arena->retained = scope->blocks;
        g_arena->retained_bytes += scope->bytes;
    }
    scope->blocks = scope->last = NULL;
    scope->count = scope->bytes = 0;
    scope->threshold = LOOP_GC_MIN_BYTES;
}

void fl_loop_gc_escape(void) {
    /* A mutable builder may belong to an enclosing scope. Promote every
     * active region before it stores a potentially younger pointer. */
    for (FLLoopGC* scope = g_loop_gc; scope; scope = scope->parent)
        loop_gc_promote(scope);
}

FLValue fl_loop_gc_end(FLLoopGC* scope, FLValue result) {
    if (!scope) return result;
    FLValue* roots[] = {&result};
    loop_gc_collect(scope, roots, 1);
    loop_gc_promote(scope);
    g_loop_gc = scope->parent;
    free(scope);
    return result;
}

/* 누적 통계 (debug level 2+) */
void fl_arena_stats(void) {
    if (!g_arena) return;
    size_t n_chunks = 0;
    ArenaChunk* c = g_arena->first;
    while (c) { n_chunks++; c = c->next; }
    fl_log(2, "gc", "아레나 청크=%zu, 총할당=%zuKB",
           n_chunks, g_arena->total_alloc / 1024);
}

/* ── 영속 풀 (DB 연결, 설정 등) ──────────────────────
   요청 생명주기 밖의 객체는 여기서 관리
   동적 확장 (기존 256 고정 제한 제거)
*/
typedef struct PermNode {
    struct PermNode* next;
    void*            ptr;
} PermNode;

static PermNode*       g_perm_head  = NULL;
static size_t          g_perm_count = 0;
static pthread_mutex_t g_perm_lock  = PTHREAD_MUTEX_INITIALIZER;

void* fl_perm_alloc(size_t size) {
    void* ptr = malloc(size);
    if (!ptr) return NULL;
    PermNode* node = (PermNode*)malloc(sizeof(PermNode));
    if (!node) { free(ptr); return NULL; }
    node->ptr = ptr;
    pthread_mutex_lock(&g_perm_lock);
    node->next = g_perm_head;
    g_perm_head = node;
    g_perm_count++;
    pthread_mutex_unlock(&g_perm_lock);
    return ptr;
}

/* 프로세스 종료 시 전체 해제 (ASAN 호환) */
void fl_perm_cleanup(void) {
    pthread_mutex_lock(&g_perm_lock);
    PermNode* n = g_perm_head;
    while (n) {
        PermNode* nx = n->next;
        free(n->ptr);
        free(n);
        n = nx;
    }
    g_perm_head  = NULL;
    g_perm_count = 0;
    pthread_mutex_unlock(&g_perm_lock);
}

/* ── RC-Heap GC — atom 보유값 전용 ──────────────────
 *
 * atom.data[0]이 가리키는 FLValue는 반드시 RC-Heap에 있어야 함.
 * Arena 리셋 후에도 살아있어야 하기 때문.
 *
 * FLObject.rc 필드를 활용:
 *   rc == 0    → heap에 없음 (arena 객체 또는 임시값)
 *   rc == 1..N → heap 객체, N개 참조
 *   rc == 0xFF → 고정 (절대 해제 안 함, DB 연결 등)
 */

/* FLValue를 malloc 힙으로 deep-copy (RC = 1로 설정) */
FLValue fl_heap_copy(FLValue v) {
    switch (v.tag) {
    case FL_INT: case FL_FLOAT: case FL_BOOL: case FL_NIL:
        return v;  /* 스칼라: 값 복사로 충분 */

    case FL_STRING: {
        FLString* src = (FLString*)v.obj;
        FLString* dst = (FLString*)malloc(sizeof(FLString) + src->len + 1);
        if (!dst) return fl_nil();
        dst->base.type = FL_STRING;
        dst->base.rc   = 1;
        dst->len = src->len;
        memcpy(dst->data, src->data, src->len + 1);
        FLValue r; r.tag = FL_STRING; r.obj = (FLObject*)dst;
        return r;
    }

    case FL_VECTOR: {
        FLVector* src = (FLVector*)v.obj;
        FLVector* dst = (FLVector*)malloc(sizeof(FLVector));
        if (!dst) return fl_nil();
        dst->base.type = FL_VECTOR;
        dst->base.rc   = 1;
        dst->len = src->len;
        dst->cap = src->len;  /* 딱 맞게 */
        dst->root = NULL;
        dst->data = src->len > 0
            ? (FLValue*)malloc(src->len * sizeof(FLValue))
            : NULL;
        for (uint32_t i = 0; i < src->len; i++)
            dst->data[i] = fl_heap_copy(fl_vec_at(src, i));
        FLValue r; r.tag = FL_VECTOR; r.obj = (FLObject*)dst;
        return r;
    }

    case FL_MAP: {
        FLMap* src = (FLMap*)v.obj;
        FLMap* dst = (FLMap*)malloc(sizeof(FLMap));
        if (!dst) return fl_nil();
        dst->base.type = FL_MAP;
        dst->base.rc   = 1;
        dst->len = src->len;
        dst->cap = src->len;
        dst->ordered = NULL;
        dst->index = NULL;
        dst->lookup = NULL;
        dst->entries = src->len > 0
            ? (FLMapEntry*)malloc(src->len * sizeof(FLMapEntry))
            : NULL;
        for (uint32_t i = 0; i < src->len; i++) {
            const FLMapEntry* entry = fl_map_entry(src, i);
            dst->entries[i].key = fl_heap_copy(entry->key);
            dst->entries[i].val = fl_heap_copy(entry->val);
        }
        FLValue r; r.tag = FL_MAP; r.obj = (FLObject*)dst;
        return r;
    }

    case FL_RECORD: {
        const FLRecord* src = (const FLRecord*)v.obj;
        FLRecord* dst = malloc(sizeof(*dst));
        if (!dst) return fl_nil();
        *dst = (FLRecord){ .base = {FL_RECORD, 1},
                           .schema = fl_heap_copy(src->schema),
                           .values = fl_heap_copy(src->values) };
        return (FLValue){ .tag = FL_RECORD, .obj = (FLObject*)dst };
    }
    case FL_FOREIGN_POINTER: {
        FLForeignPointer* dst = malloc(sizeof(*dst));
        if (!dst) return fl_nil();
        *dst = *(const FLForeignPointer*)v.obj;
        dst->base.rc = 1;
        return (FLValue){ .tag = FL_FOREIGN_POINTER, .obj = (FLObject*)dst };
    }
    case FL_FN:
        /* 함수는 shared — RC++ */
        fl_heap_retain(v);
        return v;
    }
    return fl_nil();
}

/* RC++ (heap 객체에 대한 추가 참조) */
void fl_heap_retain(FLValue v) {
    if (v.tag < FL_STRING || !v.obj) return;
    if (v.obj->rc == 0 || v.obj->rc == 0xFF) return;
    /* The runtime reserves 0xFE for builders and 0xFF for pinned objects. */
    if (v.obj->rc == 0xFD) v.obj->rc = 0x100;
    else if (v.obj->rc < UINT32_MAX) v.obj->rc++;
    else abort();
}

/* RC-- → 0이면 재귀 해제 */
void fl_heap_release(FLValue v) {
    if (v.tag < FL_STRING || !v.obj) return;
    if (v.obj->rc == 0 || v.obj->rc == 0xFF) return;
    if (v.obj->rc == 0x100) {
        v.obj->rc = 0xFD;
        return;
    }
    if (--v.obj->rc > 0) return;

    /* RC = 0 → 해제 */
    switch (v.tag) {
    case FL_STRING:
    case FL_FOREIGN_POINTER:
        free(v.obj);
        break;
    case FL_VECTOR: {
        FLVector* vp = (FLVector*)v.obj;
        for (uint32_t i = 0; i < vp->len; i++)
            fl_heap_release(vp->data[i]);
        free(vp->data);
        free(vp);
        break;
    }
    case FL_MAP: {
        FLMap* mp = (FLMap*)v.obj;
        for (uint32_t i = 0; i < mp->len; i++) {
            fl_heap_release(mp->entries[i].key);
            fl_heap_release(mp->entries[i].val);
        }
        free(mp->entries);
        fl_map_dispose_lookup(mp);
        free(mp);
        break;
    }
    case FL_RECORD: {
        FLRecord* record = (FLRecord*)v.obj;
        fl_heap_release(record->schema);
        fl_heap_release(record->values);
        free(record);
        break;
    }
    case FL_FN:
        free(v.obj);
        break;
    default: break;
    }
}

/* ── 메모리 사용량 통계 ── */
FLValue fl_memory_stats(void) {
    FLValue m = fl_map_new();

    /* /proc/self/status에서 VmRSS 읽기 */
    FILE* f = fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            long kb = 0;
            if (sscanf(line, "VmRSS: %ld kB", &kb) == 1)
                m = fl_map_set(m, fl_str_val("rss_kb"), fl_int(kb));
            if (sscanf(line, "VmPeak: %ld kB", &kb) == 1)
                m = fl_map_set(m, fl_str_val("peak_kb"), fl_int(kb));
            if (sscanf(line, "VmSize: %ld kB", &kb) == 1)
                m = fl_map_set(m, fl_str_val("virt_kb"), fl_int(kb));
        }
        fclose(f);
    }

    if (g_arena) {
        size_t n = g_arena->retained_bytes;
        for (FLLoopGC* scope = g_loop_gc; scope; scope = scope->parent)
            n += scope->bytes;
        ArenaChunk* c = g_arena->first;
        while (c) { n += c->used; c = c->next; }
        m = fl_map_set(m, fl_str_val("arena_kb"), fl_int((int64_t)(n / 1024)));
    }
    return m;
}
