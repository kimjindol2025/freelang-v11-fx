/*
 * collection.c — FreeLang Vector / Map / Closure 구현
 *
 * 메모리 전략:
 *   - 요청 처리 중 (fl_arena_begin ~ fl_arena_end): Arena에 할당
 *   - 요청 외부 (전역 define, startup): malloc 폴백 (fl_arena_alloc 내부)
 *   - 클로저(fl_fn_new): 장기 생존 가능 → 항상 malloc
 *   - 빌더(fl_vec_builder_new): heap malloc, rc=0xFE 표시, freeze로 arena 변환
 *
 * copy semantics(불변 스타일)이므로 개별 free 불필요.
 * 요청 단위로 fl_arena_end()가 전부 일괄 해제.
 * 빌더의 가변 버퍼는 동결 시 또는 소유 Arena 종료 시 해제된다.
 */

#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Arena 헬퍼 매크로 ──────────────────────────────────────────────
   fl_arena_alloc: arena 활성 시 bump 할당, 비활성 시 malloc 폴백
*/
#define A(size) fl_arena_alloc(size)

/* Radix tree over collection positions. Only nodes on the updated path
 * are copied. A freshly constructed tree can be populated in place. */
struct FLIndexNode {
    void* slots[16];
};

static unsigned index_shift(uint32_t last) {
    unsigned shift = 0;
    while (last >>= 4) shift += 4;
    return shift;
}

static void* index_at(const FLIndexNode* node, uint32_t len, uint32_t i) {
    for (unsigned shift = index_shift(len - 1); shift; shift -= 4)
        node = node->slots[(i >> shift) & 15];
    return node->slots[i & 15];
}

static FLIndexNode* index_write(FLIndexNode* node, unsigned shift,
                                uint32_t i, void* value, bool shared) {
    if (!node || shared) {
        FLIndexNode* copy = A(sizeof(*copy));
        *copy = node ? *node : (FLIndexNode){0};
        node = copy;
    }
    unsigned slot = (i >> shift) & 15;
    node->slots[slot] = shift
        ? index_write(node->slots[slot], shift - 4, i, value, shared)
        : value;
    return node;
}

static FLIndexNode* index_put(FLIndexNode* root, uint32_t len, uint32_t i,
                              void* value, bool shared) {
    unsigned shift = index_shift(i < len ? len - 1 : i);
    if (len && shift > index_shift(len - 1)) {
        FLIndexNode* parent = A(sizeof(*parent));
        *parent = (FLIndexNode){ .slots = { root } };
        root = parent;
        shared = false;
    }
    return index_write(root, shift, i, value, shared);
}

FLValue fl_vec_at(const FLVector* vec, uint32_t i) {
    return vec->root ? *(FLValue*)index_at(vec->root, vec->len, i) : vec->data[i];
}

FLValue* fl_vec_items(const FLVector* vec) {
    FLValue* items = vec->len ? A(sizeof(*items) * vec->len) : NULL;
    for (uint32_t i = 0; i < vec->len; ++i) items[i] = fl_vec_at(vec, i);
    return items;
}

FLValue fl_vec_new(void) {
    return fl_vec_from(NULL, 0);
}

static FLIndexNode* vec_build_root(const FLValue* items, uint32_t n) {
    if (!n) return NULL;
    FLValue* values = A(sizeof(*values) * n);
    memcpy(values, items, sizeof(*values) * n);
    FLIndexNode* root = NULL;
    for (uint32_t i = 0; i < n; ++i)
        root = index_put(root, i, i, &values[i], false);
    return root;
}

FLValue fl_vec_from(FLValue* items, uint32_t n) {
    FLVector* v = A(sizeof(*v));
    *v = (FLVector){ .base = {FL_VECTOR, 1}, .len = n,
                     .root = vec_build_root(items, n) };
    return (FLValue){ .tag = FL_VECTOR, .obj = (FLObject*)v };
}

FLValue fl_vec_get(FLValue vec, FLValue idx) {
    if (vec.tag != FL_VECTOR) return fl_nil();
    FLVector* v = (FLVector*)vec.obj;
    int64_t i = idx.tag == FL_FLOAT ? (int64_t)idx.f : idx.i;
    if (i < 0 || (uint64_t)i >= v->len) return fl_nil();
    return fl_vec_at(v, (uint32_t)i);
}

FLValue fl_vec_len(FLValue vec) {
    return fl_int(vec.tag == FL_VECTOR ? ((FLVector*)vec.obj)->len : 0);
}

/* ── 가변 빌더 (rc=0xFE) ─────────────────────────────────────────────
 * fl_vec_builder_new  → arena header, heap buffer, cap=16, rc=0xFE
 * fl_vec_builder_push → O(1) amortized (realloc+doubling)
 * fl_vec_builder_freeze → seal the shared header and release the buffer
 *
 * 사용 패턴:
 *   FLValue b = fl_vec_builder_new();
 *   for (...) fl_vec_builder_push(b, elem);
 *   FLValue result = fl_vec_builder_freeze(b);
 */
static void vec_builder_dispose(void* payload) {
    FLVector* v = payload;
    free(v->data);
}

FLValue fl_vec_builder_new(void) {
    FLValue* data = malloc(sizeof(*data) * 16);
    if (!data) return fl_nil();
    FLVector* v = fl_arena_alloc_managed(sizeof(*v), vec_builder_dispose);
    if (!v) { free(data); return fl_nil(); }
    *v = (FLVector){ .base = {FL_VECTOR, 0xFE}, .cap = 16, .data = data };
    FLValue r; r.tag = FL_VECTOR; r.obj = (FLObject*)v; return r;
}

void fl_vec_builder_push(FLValue b, FLValue val) {
    if (b.tag != FL_VECTOR) return;
    FLVector* v = (FLVector*)b.obj;
    if (v->base.rc != 0xFE) return;
    fl_loop_gc_escape();
    if (v->len >= v->cap) {
        uint32_t cap = v->cap <= UINT32_MAX / 2 ? v->cap * 2 : UINT32_MAX;
        size_t bytes;
        FLValue* data = cap > v->cap && !__builtin_mul_overflow((size_t)cap, sizeof(*data), &bytes)
            ? realloc(v->data, bytes) : NULL;
        if (!data) {
            fl_throw(fl_make_error("MemoryError", "vector builder cannot grow"));
            return;
        }
        v->cap = cap;
        v->data = data;
    }
    v->data[v->len++] = val;
}

FLValue fl_vec_builder_freeze(FLValue b) {
    if (b.tag != FL_VECTOR) return fl_vec_new();
    FLVector* src = (FLVector*)b.obj;
    if (src->base.rc != 0xFE) return b;   /* 이미 불변 */
    FLIndexNode* root = vec_build_root(src->data, src->len);
    fl_loop_gc_escape();
    free(src->data);
    src->data = NULL;
    src->root = root;
    src->cap = 0;
    src->base.rc = 1;
    return b;
}

static FLValue vec_write(const FLVector* src, uint32_t i, FLValue value) {
    uint32_t len = src ? src->len : 0;
    FLIndexNode* root = src ? src->root : NULL;
    if (len && !root) {
        root = vec_build_root(src->data, len);
    }
    FLValue* item = A(sizeof(*item));
    *item = value;
    FLVector* v = A(sizeof(*v));
    *v = (FLVector){
        .base = {FL_VECTOR, 1}, .len = len + (i == len),
        .root = index_put(root, len, i, item, true)
    };
    return (FLValue){ .tag = FL_VECTOR, .obj = (FLObject*)v };
}

FLValue fl_vec_push(FLValue vec, FLValue val) {
    FLVector* src = vec.tag == FL_VECTOR ? (FLVector*)vec.obj : NULL;
    if (src && src->base.rc == 0xFE) {
        fl_vec_builder_push(vec, val);
        return vec;
    }
    return vec_write(src, src ? src->len : 0, val);
}

FLValue fl_vec_set(FLValue vec, FLValue idx, FLValue val) {
    if (vec.tag != FL_VECTOR) return fl_vec_new();
    const FLVector* src = (const FLVector*)vec.obj;
    int64_t i = idx.tag == FL_FLOAT ? (int64_t)idx.f : idx.i;
    if (i < 0 || (uint64_t)i >= src->len) return vec;
    return vec_write(src, (uint32_t)i, val);
}

/* Compressed binary hash trie. Branches use the highest differing bit.
 * Leaf positions refer to the insertion-ordered tree. */
typedef struct FLMapPosition {
    uint32_t position;
    const struct FLMapPosition* next;
} FLMapPosition;

struct FLMapIndex {
    uint64_t bit;
    union {
        FLMapIndex* child[2];
        struct {
            uint64_t hash;
            const FLMapPosition* positions;
        } leaf;
    };
};

/* A read cache for bulk-built maps and RC-heap snapshots. It contains only
 * positions and is owned by the individual map, not by the lookup caller. */
struct FLMapLookup {
    size_t mask;
    uint32_t slots[];
};

static uint64_t map_hash(FLValue v) {
    uint64_t h = 1469598103934665603ULL;
    if (v.tag == FL_STRING) {
        const unsigned char* p = (const unsigned char*)((FLString*)v.obj)->data;
        for (; *p; ++p) { h ^= *p; h *= 1099511628211ULL; }
    } else if (v.tag == FL_INT || v.tag == FL_FLOAT) {
        double number = v.tag == FL_INT ? (double)v.i : v.f;
        if (number == 0) number = 0.0;
        memcpy(&h, &number, sizeof(h));
    } else if (v.tag == FL_FOREIGN_POINTER) {
        h ^= (uintptr_t)((FLForeignPointer*)v.obj)->address;
    } else {
        h ^= v.tag == FL_BOOL ? (uint64_t)v.b : (uint64_t)v.tag;
    }
    h ^= h >> 30;
    h *= UINT64_C(0xbf58476d1ce4e5b9);
    h ^= h >> 27;
    h *= UINT64_C(0x94d049bb133111eb);
    return h ^ (h >> 31);
}

static const FLMapIndex* map_leaf(const FLMapIndex* node, uint64_t hash) {
    while (node && node->bit) node = node->child[(hash & node->bit) != 0];
    return node;
}

static FLMapIndex* map_index_put(FLMapIndex* node, FLMapIndex* leaf,
                                uint64_t bit, bool shared) {
    if (node && node->bit > bit) {
        if (shared) {
            FLMapIndex* copy = A(sizeof(*copy));
            *copy = *node;
            node = copy;
        }
        unsigned child = (leaf->leaf.hash & node->bit) != 0;
        node->child[child] = map_index_put(node->child[child], leaf, bit, shared);
        return node;
    }
    if (!bit) return leaf;
    FLMapIndex* branch = A(sizeof(*branch));
    branch->bit = bit;
    unsigned child = (leaf->leaf.hash & bit) != 0;
    branch->child[child] = leaf;
    branch->child[1 - child] = node;
    return branch;
}

const FLMapEntry* fl_map_entry(const FLMap* map, uint32_t i) {
    return map->entries ? &map->entries[i] : index_at(map->ordered, map->len, i);
}

void fl_map_dispose_lookup(void* payload) {
    FLMap* map = payload;
    free(map->lookup);
}

static const FLMapLookup* map_lookup(FLMap* map) {
    FLMapLookup* current = __atomic_load_n(&map->lookup, __ATOMIC_ACQUIRE);
    if (current) return current;
    size_t cap = 8;
    while (cap / 2 < map->len) {
        if (cap > SIZE_MAX / 2) return NULL;
        cap *= 2;
    }
    if (cap > (SIZE_MAX - sizeof(FLMapLookup)) / sizeof(uint32_t)) return NULL;
    FLMapLookup* lookup = calloc(1, sizeof(*lookup) + cap * sizeof(*lookup->slots));
    if (!lookup) return NULL;
    lookup->mask = cap - 1;
    for (uint32_t i = 0; i < map->len; ++i) {
        size_t slot = map_hash(fl_map_entry(map, i)->key) & lookup->mask;
        while (lookup->slots[slot]) slot = (slot + 1) & lookup->mask;
        lookup->slots[slot] = i + 1;
    }
    /* Concurrent readers may build competing caches. Only the published
     * one belongs to the map. */
    if (!__atomic_compare_exchange_n(&map->lookup, &current, lookup, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        free(lookup);
        return current;
    }
    return lookup;
}

static uint32_t map_find_bulk(FLMap* map, uint64_t hash, FLValue key) {
    const FLMapLookup* lookup = map_lookup(map);
    if (lookup) {
        for (size_t slot = hash & lookup->mask; lookup->slots[slot];
             slot = (slot + 1) & lookup->mask) {
            uint32_t i = lookup->slots[slot] - 1;
            if (fl_truthy(fl_eq(fl_map_entry(map, i)->key, key))) return i;
        }
    } else {
        for (uint32_t i = 0; i < map->len; ++i)
            if (fl_truthy(fl_eq(fl_map_entry(map, i)->key, key))) return i;
    }
    return UINT32_MAX;
}

static uint32_t map_find_trie(const FLMap* map, const FLMapIndex* leaf,
                              uint64_t hash, FLValue key) {
    if (!leaf || leaf->leaf.hash != hash) return UINT32_MAX;
    uint32_t found = UINT32_MAX;
    for (const FLMapPosition* p = leaf->leaf.positions; p; p = p->next)
        if (fl_truthy(fl_eq(fl_map_entry(map, p->position)->key, key)))
            found = p->position;
    return found;
}

static void map_add_position(FLMap* map, uint32_t position, uint64_t hash,
                             const FLMapIndex* previous, bool shared) {
    FLMapPosition* pos = A(sizeof(*pos));
    *pos = (FLMapPosition){ .position = position };
    uint64_t diff = previous ? previous->leaf.hash ^ hash : 0;
    if (previous && !diff) pos->next = previous->leaf.positions;
    FLMapIndex* leaf = A(sizeof(*leaf));
    *leaf = (FLMapIndex){ .leaf = {hash, pos} };
    uint64_t bit = diff ? UINT64_C(1) << (63 - __builtin_clzll(diff)) : 0;
    map->index = map_index_put(map->index, leaf, bit, shared);
}

static void map_append_entry(FLMap* map, FLValue key, FLValue value, bool shared) {
    FLMapEntry* entry = A(sizeof(*entry));
    *entry = (FLMapEntry){ key, value };
    map->ordered = index_put(map->ordered, map->len, map->len, entry, shared);
    ++map->len;
}

FLValue fl_map_new(void) {
    return fl_map_from_pairs(NULL, 0);
}

FLValue fl_map_from_pairs(FLValue* kv, uint32_t n) {
    FLMap* map = n ? fl_arena_alloc_managed(sizeof(*map), fl_map_dispose_lookup)
                   : A(sizeof(*map));
    *map = (FLMap){ .base = {FL_MAP, 1} };
    for (uint32_t i = 0; i < n; ++i)
        map_append_entry(map, kv[(size_t)i * 2], kv[(size_t)i * 2 + 1], false);
    return (FLValue){ .tag = FL_MAP, .obj = (FLObject*)map };
}

FLValue fl_map_get(FLValue map, FLValue key) {
    if (map.tag != FL_MAP) return fl_nil();
    FLMap* m = (FLMap*)map.obj;
    if (!m->len) return fl_nil();
    uint64_t hash = map_hash(key);
    uint32_t i = m->index ? map_find_trie(m, map_leaf(m->index, hash), hash, key)
                          : map_find_bulk(m, hash, key);
    return i == UINT32_MAX ? fl_nil() : fl_map_entry(m, i)->val;
}

FLValue fl_map_len(FLValue map) {
    return fl_int(map.tag == FL_MAP ? ((FLMap*)map.obj)->len : 0);
}

FLValue fl_map_set(FLValue map, FLValue key, FLValue val) {
    if (map.tag == FL_RECORD) return record_set(map, key, val);
    const FLMap* src = map.tag == FL_MAP ? (const FLMap*)map.obj : NULL;
    FLMap* dst = A(sizeof(*dst));
    *dst = (FLMap){ .base = {FL_MAP, 1} };
    if (src && src->entries) {
        for (uint32_t i = 0; i < src->len; ++i)
            map_append_entry(dst, src->entries[i].key, src->entries[i].val, false);
    } else if (src) {
        dst->len = src->len;
        dst->ordered = src->ordered;
        dst->index = src->index;
    }
    /* The first structural update of a bulk map builds its own trie. It
     * never mutates or depends on the source map's flat read cache. */
    if (!dst->index) {
        for (uint32_t i = 0; i < dst->len; ++i) {
            uint64_t hash = map_hash(fl_map_entry(dst, i)->key);
            map_add_position(dst, i, hash, map_leaf(dst->index, hash), false);
        }
    }
    uint64_t hash = map_hash(key);
    const FLMapIndex* leaf = map_leaf(dst->index, hash);
    uint32_t i = map_find_trie(dst, leaf, hash, key);
    if (i == UINT32_MAX) {
        map_add_position(dst, dst->len, hash, leaf, true);
        map_append_entry(dst, key, val, true);
    } else {
        FLMapEntry* entry = A(sizeof(*entry));
        *entry = (FLMapEntry){ fl_map_entry(dst, i)->key, val };
        dst->ordered = index_put(dst->ordered, dst->len, i, entry, true);
    }
    return (FLValue){ .tag = FL_MAP, .obj = (FLObject*)dst };
}

/* Records share their schema and use positional storage. */
static const char* record_string(FLValue value) {
    return ((const FLString*)value.obj)->data;
}

static FLValue record_value(FLValue schema, FLValue values) {
    FLRecord* record = A(sizeof(*record));
    *record = (FLRecord){ .base = {FL_RECORD, 1}, .schema = schema, .values = values };
    return (FLValue){ .tag = FL_RECORD, .obj = (FLObject*)record };
}

static bool record_field_valid(const FLVector* schema, uint32_t i, FLValue value) {
    const FLVector* names = (const FLVector*)fl_vec_at(schema, 1).obj;
    const FLVector* types = (const FLVector*)fl_vec_at(schema, 2).obj;
    FLValue type = fl_vec_at(types, i);
    if (type.tag != FL_STRING || fl_vec_at(names, i).tag != FL_STRING) {
        fl_arg_error("defstruct", "필드 스키마가 잘못되었습니다");
        return false;
    }
    const char* expected = record_string(type);
    static const struct { const char* name; FLTag tag; } supported[] = {
        {"int", FL_INT}, {"float", FL_FLOAT}, {"bool", FL_BOOL}, {"nil", FL_NIL},
        {"string", FL_STRING}, {"vector", FL_VECTOR}, {"map", FL_MAP},
        {"function", FL_FN}, {"record", FL_RECORD},
    };
    if (!strcmp(expected, "any")) return true;
    if (!strcmp(expected, "number") && (value.tag == FL_INT || value.tag == FL_FLOAT))
        return true;
    for (size_t j = 0; j < sizeof(supported) / sizeof(*supported); ++j)
        if (!strcmp(expected, supported[j].name) && value.tag == supported[j].tag)
            return true;

    char detail[256];
    snprintf(detail, sizeof(detail), "%s.%s: %s 필드에 %s 값이 전달되었습니다",
             record_string(fl_vec_at(schema, 0)), record_string(fl_vec_at(names, i)),
             expected, fl_type_name(value));
    fl_arg_error("record", detail);
    return false;
}

FLValue fl_record_make(FLValue schema, FLValue values) {
    if (schema.tag != FL_VECTOR || values.tag != FL_VECTOR) {
        fl_arg_error("defstruct", "스키마와 필드 값 벡터가 필요합니다");
        return fl_nil();
    }
    const FLVector* spec = (const FLVector*)schema.obj;
    if ((spec->len != 3 && spec->len != 4) ||
        (spec->len == 4 && fl_vec_at(spec, 3).tag != FL_STRING)) {
        fl_arg_error("defstruct", "잘못된 레코드 스키마입니다");
        return fl_nil();
    }
    FLValue names = fl_vec_at(spec, 1);
    FLValue types = fl_vec_at(spec, 2);
    const FLVector* args = (const FLVector*)values.obj;
    if (fl_vec_at(spec, 0).tag != FL_STRING ||
        names.tag != FL_VECTOR || types.tag != FL_VECTOR ||
        ((const FLVector*)names.obj)->len != args->len ||
        ((const FLVector*)types.obj)->len != args->len) {
        fl_arg_error("defstruct", "스키마와 생성 인자 개수가 일치해야 합니다");
        return fl_nil();
    }
    for (uint32_t i = 0; i < args->len; ++i)
        if (!record_field_valid(spec, i, fl_vec_at(args, i))) return fl_nil();
    return record_value(schema, values);
}

static int64_t record_position(FLValue value, FLValue field, const char* op) {
    if (value.tag != FL_RECORD || field.tag != FL_STRING) {
        fl_arg_error(op, "구조체와 문자열 또는 키워드 필드 이름이 필요합니다");
        return -1;
    }
    const FLRecord* record = (const FLRecord*)value.obj;
    const FLVector* schema = (const FLVector*)record->schema.obj;
    const FLVector* names = (const FLVector*)fl_vec_at(schema, 1).obj;
    for (uint32_t i = 0; i < names->len; ++i)
        if (fl_truthy(fl_eq(fl_vec_at(names, i), field))) return i;

    char message[256];
    snprintf(message, sizeof(message), "%s에 정의되지 않은 필드 %s",
             record_string(fl_vec_at(schema, 0)), record_string(field));
    fl_throw(fl_make_error("FieldError", message));
    return -1;
}

FLValue record_get(FLValue value, FLValue field) {
    int64_t i = record_position(value, field, "record-get");
    if (i < 0) return fl_nil();
    const FLRecord* record = (const FLRecord*)value.obj;
    return fl_vec_at((const FLVector*)record->values.obj, (uint32_t)i);
}

FLValue record_set(FLValue value, FLValue field, FLValue replacement) {
    int64_t i = record_position(value, field, "record-set");
    if (i < 0) return fl_nil();
    const FLRecord* record = (const FLRecord*)value.obj;
    if (!record_field_valid((const FLVector*)record->schema.obj, (uint32_t)i, replacement))
        return fl_nil();
    return record_value(record->schema, fl_vec_set(record->values, fl_int(i), replacement));
}

FLMapEntry fl_record_entry(const FLRecord* record, uint32_t i) {
    const FLVector* spec = (const FLVector*)record->schema.obj;
    const FLVector* names = (const FLVector*)fl_vec_at(spec, 1).obj;
    const FLVector* values = (const FLVector*)record->values.obj;
    return (FLMapEntry){fl_vec_at(names, i), fl_vec_at(values, i)};
}

FLValue fl_record_to_map(FLValue value) {
    fl_expect_arg("record->map", 1, 'r', value);
    const FLRecord* record = (const FLRecord*)value.obj;
    uint32_t count = ((const FLVector*)record->values.obj)->len;
    if (!count) return fl_map_new();
    size_t bytes;
    FLValue* pairs = __builtin_mul_overflow((size_t)count, 2 * sizeof(*pairs), &bytes)
        ? NULL : malloc(bytes);
    if (!pairs) {
        fl_throw(fl_make_error("MemoryError", "record->map could not allocate field pairs"));
        return fl_nil();
    }
    for (uint32_t i = 0; i < count; ++i) {
        FLMapEntry entry = fl_record_entry(record, i);
        pairs[(size_t)i * 2] = entry.key;
        pairs[(size_t)i * 2 + 1] = entry.val;
    }
    FLValue result = fl_map_from_pairs(pairs, count);
    free(pairs);
    return result;
}

typedef struct RecordComparePair {
    const FLObject* left;
    const FLObject* right;
    const struct RecordComparePair* parent;
} RecordComparePair;

/* Aggregate field comparison is local to record equality. Keep the existing
 * equality contract for standalone maps, vectors and scalar values. */
static bool record_fields_equal(FLValue a, FLValue b, const RecordComparePair* ancestors) {
    if (a.tag != b.tag ||
        (a.tag != FL_RECORD && a.tag != FL_VECTOR && a.tag != FL_MAP))
        return fl_truthy(fl_eq(a, b));

    if (a.obj == b.obj) return true;
    for (const RecordComparePair* p = ancestors; p; p = p->parent)
        if (p->left == a.obj && p->right == b.obj) return true;
    RecordComparePair pair = {a.obj, b.obj, ancestors};

    if (a.tag == FL_RECORD) {
        const FLRecord* left = (const FLRecord*)a.obj;
        const FLRecord* right = (const FLRecord*)b.obj;
        return record_fields_equal(left->schema, right->schema, &pair) &&
               record_fields_equal(left->values, right->values, &pair);
    }
    if (a.tag == FL_VECTOR) {
        const FLVector* left = (const FLVector*)a.obj;
        const FLVector* right = (const FLVector*)b.obj;
        if (left->len != right->len) return false;
        for (uint32_t i = 0; i < left->len; ++i)
            if (!record_fields_equal(fl_vec_at(left, i), fl_vec_at(right, i), &pair))
                return false;
        return true;
    }

    const FLMap* left = (const FLMap*)a.obj;
    const FLMap* right = (const FLMap*)b.obj;
    if (left->len != right->len) return false;
    /* Compare entries in insertion order, including duplicate literal keys. */
    for (uint32_t i = 0; i < left->len; ++i) {
        const FLMapEntry* l = fl_map_entry(left, i);
        const FLMapEntry* r = fl_map_entry(right, i);
        if (!record_fields_equal(l->key, r->key, &pair) ||
            !record_fields_equal(l->val, r->val, &pair)) return false;
    }
    return true;
}

bool fl_record_equal(FLValue a, FLValue b) {
    return a.tag == FL_RECORD && b.tag == FL_RECORD && record_fields_equal(a, b, NULL);
}

/* ── S7: Closure ──
   클로저는 전역 핸들러로 등록될 수 있어 요청 수명보다 길게 생존.
   반드시 malloc 사용 (Arena 비사용).
*/
FLValue fl_fn_new(FLValue (*call)(FLClosure*, int, FLValue*),
                  uint32_t nenv, FLValue* env) {
    FLClosure* cl = malloc(sizeof(FLClosure) + sizeof(FLValue) * nenv);
    cl->base.type = FL_FN; cl->base.rc = 1;
    cl->call = call; cl->nenv = nenv; cl->hot_count = 0;
    for (uint32_t i = 0; i < nenv; i++) cl->env[i] = env[i];
    FLValue r; r.tag = FL_FN; r.obj = (FLObject*)cl; return r;
}

FLValue fl_fn_call(FLValue fn, int argc, FLValue* argv) {
    fl_expect_arg("call", 1, 'f', fn);
    if (argc < 0 || (argc && !argv)) {
        fl_arg_error("call", "invalid argument vector");
        return fl_nil();
    }
    FLClosure* cl = (FLClosure*)fn.obj;
    return cl->call(cl, argc, argv);
}

/* ── S8: 고차함수 ── */

FLValue fl_map_fn(FLValue fn, FLValue vec) {
    if (vec.tag != FL_VECTOR) return fl_vec_new();
    FLVector* v = (FLVector*)vec.obj;
    if (v->len == 0) return fl_vec_new();
    /* O(n): 결과 크기 확정(입력 동일) → 단일 arena 배열 */
    FLValue* tmp = (FLValue*)malloc(sizeof(FLValue) * v->len);
    if (!tmp) return fl_vec_new();
    for (uint32_t i = 0; i < v->len; i++) {
        FLValue elem = fl_vec_at(v, i);
        tmp[i] = fl_fn_call(fn, 1, &elem);
    }
    FLValue r = fl_vec_from(tmp, v->len);
    free(tmp);
    return r;
}

FLValue fl_filter_fn(FLValue fn, FLValue vec) {
    if (vec.tag != FL_VECTOR) return fl_vec_new();
    FLVector* v = (FLVector*)vec.obj;
    if (v->len == 0) return fl_vec_new();
    /* O(n): 최대 n개 → C 배열 수집 후 fl_vec_from */
    FLValue* tmp = (FLValue*)malloc(sizeof(FLValue) * v->len);
    if (!tmp) return fl_vec_new();
    uint32_t len = 0;
    for (uint32_t i = 0; i < v->len; i++) {
        FLValue elem = fl_vec_at(v, i);
        if (fl_truthy(fl_fn_call(fn, 1, &elem))) tmp[len++] = elem;
    }
    FLValue r = fl_vec_from(tmp, len);
    free(tmp);
    return r;
}

/* for-each: 부작용 전용 반복, nil 반환 */
void fl_for_each(FLValue fn, FLValue vec) {
    if (vec.tag != FL_VECTOR) return;
    FLVector* v = (FLVector*)vec.obj;
    for (uint32_t i = 0; i < v->len; i++) {
        FLValue elem = fl_vec_at(v, i);
        fl_fn_call(fn, 1, &elem);
    }
}

/* distinct: 중복 제거 (순서 유지, O(n²)) */
FLValue distinct(FLValue vec) {
    if (vec.tag != FL_VECTOR) return fl_vec_new();
    FLVector* v = (FLVector*)vec.obj;
    if (v->len == 0) return fl_vec_new();
    FLValue* tmp = (FLValue*)malloc(sizeof(FLValue) * v->len);
    if (!tmp) return fl_vec_new();
    uint32_t len = 0;
    for (uint32_t i = 0; i < v->len; i++) {
        int found = 0;
        for (uint32_t j = 0; j < len; j++) {
            if (fl_truthy(fl_eq(fl_vec_at(v, i), tmp[j]))) { found = 1; break; }
        }
        if (!found) tmp[len++] = fl_vec_at(v, i);
    }
    FLValue r = fl_vec_from(tmp, len);
    free(tmp);
    return r;
}

FLValue fl_reduce_fn(FLValue fn, FLValue init, FLValue vec) {
    if (vec.tag != FL_VECTOR) return init;
    FLVector* v = (FLVector*)vec.obj;
    FLValue acc = init;
    for (uint32_t i = 0; i < v->len; i++) {
        FLValue args[2] = { acc, fl_vec_at(v, i) };
        acc = fl_fn_call(fn, 2, args);
    }
    return acc;
}

/* ── S9: 맵 accessor ── */

FLValue fl_map_keys(FLValue map) {
    if (map.tag != FL_MAP) return fl_vec_new();
    FLMap* m = (FLMap*)map.obj;
    if (m->len == 0) return fl_vec_new();
    FLValue* tmp = (FLValue*)malloc(sizeof(FLValue) * m->len);
    if (!tmp) return fl_vec_new();
    for (uint32_t i = 0; i < m->len; i++) tmp[i] = fl_map_entry(m, i)->key;
    FLValue r = fl_vec_from(tmp, m->len); free(tmp); return r;
}

FLValue fl_map_vals(FLValue map) {
    if (map.tag != FL_MAP) return fl_vec_new();
    FLMap* m = (FLMap*)map.obj;
    if (m->len == 0) return fl_vec_new();
    FLValue* tmp = (FLValue*)malloc(sizeof(FLValue) * m->len);
    if (!tmp) return fl_vec_new();
    for (uint32_t i = 0; i < m->len; i++) tmp[i] = fl_map_entry(m, i)->val;
    FLValue r = fl_vec_from(tmp, m->len); free(tmp); return r;
}

FLValue fl_map_entries(FLValue map) {
    if (map.tag != FL_MAP) return fl_vec_new();
    FLMap* m = (FLMap*)map.obj;
    if (m->len == 0) return fl_vec_new();
    FLValue* tmp = (FLValue*)malloc(sizeof(FLValue) * m->len);
    if (!tmp) return fl_vec_new();
    for (uint32_t i = 0; i < m->len; i++) {
        FLValue pair[2] = { fl_map_entry(m, i)->key, fl_map_entry(m, i)->val };
        tmp[i] = fl_vec_from(pair, 2);
    }
    FLValue r = fl_vec_from(tmp, m->len); free(tmp); return r;
}

/* ── S12: bridge builtins ── */

FLValue null_p(FLValue v) {
    return fl_bool(v.tag == FL_NIL);
}

FLValue get(FLValue obj, FLValue key) {
    if (obj.tag == FL_RECORD) return record_get(obj, key);
    if (obj.tag == FL_MAP) return fl_map_get(obj, key);
    if (obj.tag == FL_VECTOR) {
        fl_expect_arg("get", 2, 'i', key);
        return fl_vec_get(obj, key);
    }
    if (obj.tag == FL_STRING) {
        fl_expect_arg("get", 2, 'i', key);
        int64_t idx = key.i;
        const char* s = ((FLString*)obj.obj)->data;
        int64_t len = (int64_t)strlen(s);
        if (idx < 0 || idx >= len) return fl_nil();
        char buf[2] = { s[idx], '\0' };
        return fl_str_val(buf);
    }
    fl_expect_arg("get", 1, 'c', obj);
    return fl_nil();
}

FLValue length(FLValue obj) {
    if (obj.tag == FL_RECORD) return fl_vec_len(((const FLRecord*)obj.obj)->values);
    if (obj.tag == FL_VECTOR) return fl_vec_len(obj);
    if (obj.tag == FL_MAP)    return fl_map_len(obj);
    if (obj.tag == FL_STRING) return fl_int((int64_t)strlen(((FLString*)obj.obj)->data));
    return fl_int(0);
}

FLValue char_at(FLValue str, FLValue idx) {
    return get(str, idx);
}

/* ── S15: stdlib bridge ── */

FLValue fl_vec_slice(FLValue vec, FLValue start, FLValue end) {
    if (vec.tag != FL_VECTOR) return fl_vec_new();
    FLVector* v = (FLVector*)vec.obj;
    int64_t s = start.tag == FL_INT ? start.i : 0;
    int64_t e = end.tag == FL_INT ? (end.i < 0 ? (int64_t)v->len + end.i + 1 : end.i) : (int64_t)v->len;
    if (s < 0) s = 0;
    if (e > (int64_t)v->len) e = (int64_t)v->len;
    if (s >= e) return fl_vec_new();
    /* O(n): fl_vec_from으로 단일 alloc */
    uint32_t count = (uint32_t)(e - s);
    FLValue* items = count ? A(sizeof(*items) * count) : NULL;
    for (uint32_t i = 0; i < count; ++i) items[i] = fl_vec_at(v, (uint32_t)s + i);
    return fl_vec_from(items, count);
}

FLValue fl_vec_last(FLValue vec) {
    if (vec.tag != FL_VECTOR) return fl_nil();
    FLVector* v = (FLVector*)vec.obj;
    return v->len > 0 ? fl_vec_at(v, v->len-1) : fl_nil();
}

FLValue fl_map_del(FLValue map, FLValue key) {
    if (map.tag != FL_MAP) return map;
    FLMap* m = (FLMap*)map.obj;
    FLValue r = fl_map_new();
    for (uint32_t i = 0; i < m->len; i++)
        if (!fl_truthy(fl_eq(fl_map_entry(m, i)->key, key)))
            r = fl_map_set(r, fl_map_entry(m, i)->key, fl_map_entry(m, i)->val);
    return r;
}

FLValue fl_map_merge(FLValue a, FLValue b) {
    if (a.tag != FL_MAP) return b;
    if (b.tag != FL_MAP) return a;
    FLValue r = a;
    FLMap* mb = (FLMap*)b.obj;
    for (uint32_t i = 0; i < mb->len; i++)
        r = fl_map_set(r, fl_map_entry(mb, i)->key, fl_map_entry(mb, i)->val);
    return r;
}

FLValue append(FLValue v1, FLValue v2) {
    if (v1.tag != FL_VECTOR) return v2;
    if (v2.tag != FL_VECTOR) return v1;
    FLVector* va = (FLVector*)v1.obj;
    FLVector* vb = (FLVector*)v2.obj;
    FLValue r = fl_vec_new();
    for (uint32_t i = 0; i < va->len; i++)
        r = fl_vec_push(r, fl_vec_at(va, i));
    for (uint32_t i = 0; i < vb->len; i++)
        r = fl_vec_push(r, fl_vec_at(vb, i));
    return r;
}
