/* ============================================================
 * fx-builtin-shim.c
 *
 * 설치본 cgc-bin(param/map 정상)은 sqlite_*·server_req_body 를
 * 빌트인으로 모른다 → 코드젠이 `fl_fn_call(sqlite_open, ...)` 형태로
 * 생성한다. 그 첫 인자는 FLValue(클로저)여야 하므로, 동명의 전역
 * 클로저를 만들어 실제 구현 fxb_*(sqlite.c/http.c)로 디스패치한다.
 *
 * constructor 로 초기화: arena 미초기화(g_arena=NULL) 시 fl_fn_new 가
 * malloc 폴백으로 영속 객체를 만들므로 전역 보관에 안전.
 * ============================================================ */
#include "runtime.h"

/* 전역 클로저 실체 (runtime.h 의 extern 선언과 1:1) */
FLValue sqlite_open, sqlite_query, sqlite_exec, sqlite_one;
FLValue sqlite_query_p, sqlite_exec_p, sqlite_one_p, sqlite_close;
FLValue server_req_body;
/* throw shim: old cgc-bin generates fl_fn_call(throw,...) for (throw expr) */
/* In C (not C++), 'throw' is a valid identifier */
FLValue throw;
/* hash_map shim: old cgc-bin generates fl_fn_call(hash_map, n, kv) for (hash-map ...) */
FLValue hash_map;

/* Validate before indexing argv, including calls from older seed compilers. */
#define SHIM_ARG(i, kind) fl_expect_arg(name, (i) + 1, (kind), args[i])
#define SHIM(public_name, count, expression) \
    static FLValue w_##public_name(FLClosure* closure, int argc, FLValue* args) { \
        (void)closure; \
        const char* name = #public_name; \
        if (argc != (count)) return fl_arity_error(name, count, argc); \
        return (expression); \
    }
SHIM(sqlite_open, 1, fxb_sqlite_open(SHIM_ARG(0, 's')))
SHIM(sqlite_query, 2, fxb_sqlite_query(SHIM_ARG(0, 's'), SHIM_ARG(1, 's')))
SHIM(sqlite_exec, 2, fxb_sqlite_exec(SHIM_ARG(0, 's'), SHIM_ARG(1, 's')))
SHIM(sqlite_one, 2, fxb_sqlite_one(SHIM_ARG(0, 's'), SHIM_ARG(1, 's')))
SHIM(sqlite_query_p, 3, fxb_sqlite_query_p(SHIM_ARG(0, 's'), SHIM_ARG(1, 's'), SHIM_ARG(2, 'p')))
SHIM(sqlite_exec_p, 3, fxb_sqlite_exec_p(SHIM_ARG(0, 's'), SHIM_ARG(1, 's'), SHIM_ARG(2, 'p')))
SHIM(sqlite_one_p, 3, fxb_sqlite_one_p(SHIM_ARG(0, 's'), SHIM_ARG(1, 's'), SHIM_ARG(2, 'p')))
SHIM(sqlite_close, 1, fxb_sqlite_close(SHIM_ARG(0, 's')))
SHIM(server_req_body, 1, fxb_server_req_body(SHIM_ARG(0, 'm')))
SHIM(throw, 1, (fl_throw(args[0]), fl_nil()))
#undef SHIM
#undef SHIM_ARG

static FLValue w_hash_map(FLClosure* s,int ac,FLValue* a){
    (void)s;
    if (ac < 0 || ac % 2) {
        fl_throw(fl_make_error("ArityError", "hash-map requires complete key/value pairs"));
        return fl_nil();
    }
    FLValue m = fl_map_new();
    for (int i = 0; i+1 < ac; i+=2) m = fl_map_set(m, a[i], a[i+1]);
    return m;
}

__attribute__((constructor))
static void fx_builtin_shim_init(void) {
    sqlite_open     = fl_fn_new(w_sqlite_open,    0, NULL);
    sqlite_query    = fl_fn_new(w_sqlite_query,   0, NULL);
    sqlite_exec     = fl_fn_new(w_sqlite_exec,    0, NULL);
    sqlite_one      = fl_fn_new(w_sqlite_one,     0, NULL);
    sqlite_query_p  = fl_fn_new(w_sqlite_query_p, 0, NULL);
    sqlite_exec_p   = fl_fn_new(w_sqlite_exec_p,  0, NULL);
    sqlite_one_p    = fl_fn_new(w_sqlite_one_p,   0, NULL);
    sqlite_close    = fl_fn_new(w_sqlite_close,   0, NULL);
    server_req_body = fl_fn_new(w_server_req_body,0, NULL);
    throw           = fl_fn_new(w_throw,           0, NULL);
    hash_map        = fl_fn_new(w_hash_map,        0, NULL);
}
