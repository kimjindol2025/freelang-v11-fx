#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

/* 스레드마다 독립된 try 스택 */
__thread FLTryFrame fl_try_stack[FL_TRY_MAX];
__thread int fl_try_top = 0;

/* FL 소스 라인 추적 (cgc-main이 throw 직전에 설정) */
int __fl_throw_line = 0;

/* ── 콜스택 추적 ── */
#define FL_CALLSTACK_MAX 64
__thread const char* __fl_callstack[FL_CALLSTACK_MAX];
__thread int         __fl_callstack_line[FL_CALLSTACK_MAX];
__thread int __fl_callstack_depth = 0;

void fl_push_frame(const char* fn) {
    if (__fl_callstack_depth < FL_CALLSTACK_MAX) {
        __fl_callstack[__fl_callstack_depth]      = fn;
        __fl_callstack_line[__fl_callstack_depth] = 0;
        __fl_callstack_depth++;
    }
}
void fl_push_frame_ln(const char* fn, int line) {
    if (__fl_callstack_depth < FL_CALLSTACK_MAX) {
        __fl_callstack[__fl_callstack_depth]      = fn;
        __fl_callstack_line[__fl_callstack_depth] = line;
        __fl_callstack_depth++;
        if (line > 0) __fl_throw_line = line;
    }
}
void fl_pop_frame(void) {
    if (__fl_callstack_depth > 0) __fl_callstack_depth--;
}

static void print_uncaught(FLValue err) {
    int lineno = __fl_throw_line;
    char locbuf[32] = "";
    if (lineno > 0) snprintf(locbuf, sizeof(locbuf), " (line %d)", lineno);
    if (err.tag == FL_STRING && err.obj)
        fprintf(stderr, "Uncaught error%s: %s\n", locbuf, ((FLString*)err.obj)->data);
    else if (err.tag == FL_MAP) {
        FLValue msg = fl_map_get(err, fl_str_val("message"));
        if (msg.tag == FL_STRING && msg.obj)
            fprintf(stderr, "Uncaught error%s: %s\n", locbuf, ((FLString*)msg.obj)->data);
        else fprintf(stderr, "Uncaught error%s\n", locbuf);
    } else fprintf(stderr, "Uncaught error%s\n", locbuf);
    /* 콜스택 출력 */
    if (__fl_callstack_depth > 0) {
        fprintf(stderr, "Stack trace:\n");
        for (int i = __fl_callstack_depth - 1; i >= 0; i--) {
            int ln = __fl_callstack_line[i];
            if (ln > 0)
                fprintf(stderr, "  at %s (line %d)\n", __fl_callstack[i], ln);
            else
                fprintf(stderr, "  at %s\n", __fl_callstack[i]);
        }
    }
}

void fl_throw(FLValue err) {
    if (fl_try_top <= 0) {
        print_uncaught(err);
        exit(1);
    }
    fl_try_stack[fl_try_top - 1].err = err;
    longjmp(fl_try_stack[fl_try_top - 1].buf, 1);
}

void fl_arg_error(const char* function, const char* detail) {
    char msg[512];
    snprintf(msg, sizeof(msg), "TypeError: %s — %s", function, detail);
    fl_throw(fl_make_error("TypeError", msg));
}

FLValue fl_arity_error(const char* function, uint32_t expected, uint32_t actual) {
    char message[384];
    snprintf(message, sizeof(message), "ArityError: %s expects %u argument(s), got %u",
             function, (unsigned)expected, (unsigned)actual);
    fl_throw(fl_make_error("ArityError", message));
    return fl_nil();
}

FLValue fl_arity_range_error(const char* function, uint32_t minimum, int maximum, uint32_t actual) {
    char message[384];
    if (maximum < 0)
        snprintf(message, sizeof(message), "ArityError: %s expects at least %u argument(s), got %u",
                 function, (unsigned)minimum, (unsigned)actual);
    else
        snprintf(message, sizeof(message), "ArityError: %s expects %u to %d argument(s), got %u",
                 function, (unsigned)minimum, maximum, (unsigned)actual);
    fl_throw(fl_make_error("ArityError", message));
    return fl_nil();
}

FLValue fl_expect_arg(const char* function, uint32_t position, char kind, FLValue value) {
    unsigned allowed;
    const char* expected;
    switch (kind) {
    case 's': allowed = 1u << FL_STRING; expected = "string"; break;
    case 'i': allowed = 1u << FL_INT; expected = "integer"; break;
    case 'F': allowed = 1u << FL_FLOAT; expected = "float"; break;
    case 'B': allowed = 1u << FL_BOOL; expected = "boolean"; break;
    case 'N': allowed = 1u << FL_NIL; expected = "nil"; break;
    case 'v': allowed = 1u << FL_VECTOR; expected = "vector"; break;
    case 'm': allowed = 1u << FL_MAP; expected = "map"; break;
    case 'f': allowed = 1u << FL_FN; expected = "function"; break;
    case 't':
        if (value.tag == FL_VECTOR && value.obj && value.obj->rc == 0xFF) return value;
        allowed = 0; expected = "atom"; break;
    case 'r': allowed = 1u << FL_RECORD; expected = "record"; break;
    case 'n': allowed = (1u << FL_INT) | (1u << FL_FLOAT); expected = "number"; break;
    case 'a': allowed = (1u << FL_MAP) | (1u << FL_RECORD); expected = "map or record"; break;
    case 'c': allowed = (1u << FL_MAP) | (1u << FL_VECTOR) | (1u << FL_STRING);
              expected = "map, vector or string"; break;
    case 'q': allowed = (1u << FL_VECTOR) | (1u << FL_STRING); expected = "vector or string"; break;
    case 'h': allowed = (1u << FL_FN) | (1u << FL_STRING); expected = "function or string"; break;
    case 'b': allowed = (1u << FL_STRING) | (1u << FL_NIL); expected = "string or nil"; break;
    case 'd': allowed = (1u << FL_MAP) | (1u << FL_NIL); expected = "map or nil"; break;
    case 'p': allowed = (1u << FL_VECTOR) | (1u << FL_NIL); expected = "vector or nil"; break;
    case 'l': allowed = (1u << FL_MAP) | (1u << FL_VECTOR) | (1u << FL_STRING) |
                        (1u << FL_RECORD) | (1u << FL_NIL);
              expected = "collection, string or nil"; break;
    default: return value;
    }
    if (!(allowed & (1u << value.tag))) {
        char detail[192];
        if (position)
            snprintf(detail, sizeof(detail), "argument %u expects %s, got %s",
                     (unsigned)position, expected, fl_type_name(value));
        else
            snprintf(detail, sizeof(detail), "return expects %s, got %s",
                     expected, fl_type_name(value));
        fl_arg_error(function, detail);
    }
    return value;
}

FLValue fl_cgc_fail(void) {
    exit(1);
    return fl_nil();
}

FLValue fl_make_error(const char* type, const char* msg) {
    FLValue m = fl_map_new();
    m = fl_map_set(m, fl_str_val("type"),    fl_str_val(type));
    m = fl_map_set(m, fl_str_val("message"), fl_str_val(msg));
    return m;
}
