#include "runtime.h"
#include <ffi.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*NativeFunction)(void);

#ifdef _WIN32
#include <windows.h>
typedef HMODULE LibraryHandle;
static SRWLOCK library_lock = SRWLOCK_INIT;

static void lock_libraries(void) { AcquireSRWLockExclusive(&library_lock); }
static void unlock_libraries(void) { ReleaseSRWLockExclusive(&library_lock); }

static LibraryHandle open_library(const char* path, char* detail, size_t size) {
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (!count) {
        snprintf(detail, size, "invalid UTF-8 library path (Windows error %lu)", GetLastError());
        return NULL;
    }
    wchar_t* wide = calloc((size_t)count, sizeof(*wide));
    if (!wide) {
        snprintf(detail, size, "cannot allocate the library path");
        return NULL;
    }
    LibraryHandle handle = NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, count))
        handle = LoadLibraryW(wide);
    DWORD error = handle ? 0 : GetLastError();
    free(wide);
    if (!handle) snprintf(detail, size, "LoadLibraryW error %lu", error);
    return handle;
}

static void close_library(LibraryHandle handle) { FreeLibrary(handle); }

static NativeFunction lookup_symbol(LibraryHandle handle, const char* name,
                                    char* detail, size_t size) {
    FARPROC address = GetProcAddress(handle, name);
    if (!address) snprintf(detail, size, "GetProcAddress error %lu", GetLastError());
    return address ? FFI_FN(address) : NULL;
}
#else
#include <dlfcn.h>
#include <pthread.h>
typedef void* LibraryHandle;
static pthread_mutex_t library_lock = PTHREAD_MUTEX_INITIALIZER;

static void lock_libraries(void) { pthread_mutex_lock(&library_lock); }
static void unlock_libraries(void) { pthread_mutex_unlock(&library_lock); }

static LibraryHandle open_library(const char* path, char* detail, size_t size) {
    LibraryHandle handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* error = dlerror();
        snprintf(detail, size, "%s", error ? error : "dlopen failed");
    }
    return handle;
}

static void close_library(LibraryHandle handle) { dlclose(handle); }

static NativeFunction lookup_symbol(LibraryHandle handle, const char* name,
                                    char* detail, size_t size) {
    dlerror();
    void* address = dlsym(handle, name);
    const char* error = dlerror();
    if (error || !address) {
        snprintf(detail, size, "%s", error ? error : "symbol resolved to a null address");
        return NULL;
    }
    return FFI_FN(address);
}
#endif

typedef struct LoadedLibrary {
    struct LoadedLibrary* next;
    LibraryHandle handle;
    char path[];
} LoadedLibrary;

/* Keep one loader reference per path until process exit. Native functions may
 * return pointers to library storage and the same pointer may have many FX aliases. */
static LoadedLibrary* libraries;

static LibraryHandle find_library(const char* path) {
    for (LoadedLibrary* lib = libraries; lib; lib = lib->next)
        if (strcmp(lib->path, path) == 0) return lib->handle;
    return NULL;
}

static FLValue ffi_error(const char* kind, const char* target, const char* detail) {
    char message[768];
    snprintf(message, sizeof(message), "%s: ffi-call %s: %s", kind, target, detail);
    fl_throw(fl_make_error(kind, message));
    return fl_nil();
}

static LibraryHandle load_library(const char* path) {
    lock_libraries();
    LibraryHandle handle = find_library(path);
    unlock_libraries();
    if (handle) return handle;

    size_t size = strlen(path) + 1;
    LoadedLibrary* lib = malloc(sizeof(*lib) + size);
    if (!lib) {
        ffi_error("MemoryError", "library", "cannot allocate the library cache entry");
        return NULL;
    }
    memcpy(lib->path, path, size);
    char detail[384];
    lib->handle = open_library(path, detail, sizeof(detail));
    if (!lib->handle) {
        free(lib);
        ffi_error("FFILoadError", path, detail);
        return NULL;
    }

    /* Another thread can load this path while the OS loader runs. */
    lock_libraries();
    handle = find_library(path);
    if (!handle) {
        lib->next = libraries;
        libraries = lib;
        handle = lib->handle;
        lib = NULL;
    }
    unlock_libraries();
    if (lib) {
        close_library(lib->handle);
        free(lib);
    }
    return handle;
}

typedef enum {
    NATIVE_INVALID, NATIVE_VOID, NATIVE_INT, NATIVE_FLOAT, NATIVE_DOUBLE,
    NATIVE_STRING, NATIVE_POINTER
} NativeKind;

typedef union {
    int integer;
    ffi_sarg signed_result;
    float single;
    double real;
    void* pointer;
} NativeValue;

static bool has_nul(const FLString* string) {
    return memchr(string->data, '\0', string->len) != NULL;
}

static NativeKind native_type(FLValue value) {
    if (value.tag != FL_STRING) return NATIVE_INVALID;
    const FLString* string = (const FLString*)value.obj;
    if (has_nul(string)) return NATIVE_INVALID;
    if (strcmp(string->data, "void") == 0) return NATIVE_VOID;
    if (strcmp(string->data, "int") == 0) return NATIVE_INT;
    if (strcmp(string->data, "float") == 0) return NATIVE_FLOAT;
    if (strcmp(string->data, "double") == 0) return NATIVE_DOUBLE;
    if (strcmp(string->data, "char*") == 0) return NATIVE_STRING;
    if (strcmp(string->data, "void*") == 0) return NATIVE_POINTER;
    return NATIVE_INVALID;
}

static ffi_type* ffi_native_type(NativeKind kind) {
    switch (kind) {
        case NATIVE_VOID: return &ffi_type_void;
        case NATIVE_INT: return &ffi_type_sint;
        case NATIVE_FLOAT: return &ffi_type_float;
        case NATIVE_DOUBLE: return &ffi_type_double;
        case NATIVE_STRING: case NATIVE_POINTER: return &ffi_type_pointer;
        default: return NULL;
    }
}

static const char* argument_error(NativeKind kind, FLValue value, NativeValue* native) {
    switch (kind) {
        case NATIVE_INT:
            if (value.tag != FL_INT || value.i < INT_MIN || value.i > INT_MAX)
                return "expected an integer representable as C int";
            native->integer = (int)value.i;
            return NULL;
        case NATIVE_FLOAT:
        case NATIVE_DOUBLE: {
            if (value.tag != FL_INT && value.tag != FL_FLOAT)
                return "expected an FX number";
            double number = value.tag == FL_INT ? (double)value.i : value.f;
            if (kind == NATIVE_DOUBLE) native->real = number;
            else {
                if (isfinite(number) && (number > FLT_MAX || number < -FLT_MAX))
                    return "number is out of range for C float";
                native->single = (float)number;
            }
            return NULL;
        }
        case NATIVE_STRING:
            if (value.tag == FL_NIL) native->pointer = NULL;
            else if (value.tag != FL_STRING || has_nul((const FLString*)value.obj))
                return "expected nil or a string without embedded NUL bytes";
            return NULL;
        case NATIVE_POINTER:
            if (value.tag == FL_NIL) native->pointer = NULL;
            else if (value.tag == FL_FOREIGN_POINTER)
                native->pointer = ((const FLForeignPointer*)value.obj)->address;
            else return "expected nil or an opaque void* from ffi-call";
            return NULL;
        default:
            return "invalid parameter type in signature";
    }
}

static FLValue foreign_pointer(void* address) {
    if (!address) return fl_nil();
    FLForeignPointer* pointer = fl_arena_alloc(sizeof(*pointer));
    if (!pointer) return ffi_error("MemoryError", "return", "cannot allocate the opaque pointer");
    *pointer = (FLForeignPointer){ .base = {FL_FOREIGN_POINTER, 1}, .address = address };
    return (FLValue){ .tag = FL_FOREIGN_POINTER, .obj = (FLObject*)pointer };
}

enum { MAX_FFI_ARGS = 32 };

FLValue fl_ffi_call(FLValue library, FLValue symbol, FLValue result_type,
                    FLValue argument_types, FLValue arguments) {
    fl_expect_arg("ffi-call", 1, 's', library);
    fl_expect_arg("ffi-call", 2, 's', symbol);
    fl_expect_arg("ffi-call", 3, 's', result_type);
    fl_expect_arg("ffi-call", 4, 'v', argument_types);
    fl_expect_arg("ffi-call", 5, 'v', arguments);
    const FLString* path = (const FLString*)library.obj;
    const FLString* name = (const FLString*)symbol.obj;
    if (!path->len || has_nul(path)) {
        fl_arg_error("ffi-call", "library must be a nonempty string without NUL bytes");
        return fl_nil();
    }
    if (!name->len || has_nul(name)) {
        fl_arg_error("ffi-call", "symbol must be a nonempty string without NUL bytes");
        return fl_nil();
    }

    NativeKind result_kind = native_type(result_type);
    if (result_kind == NATIVE_INVALID)
        return ffi_error("FFISignatureError", name->data, "unsupported return type");
    const FLVector* types = (const FLVector*)argument_types.obj;
    const FLVector* args = (const FLVector*)arguments.obj;
    if (types->len > MAX_FFI_ARGS)
        return ffi_error("FFISignatureError", name->data, "signature exceeds 32 arguments");
    if (types->len != args->len)
        return fl_arity_error("ffi-call signature", types->len, args->len);

    ffi_type* ffi_types[MAX_FFI_ARGS];
    NativeValue native_args[MAX_FFI_ARGS];
    void* arg_ptrs[MAX_FFI_ARGS];
    const FLString* strings[MAX_FFI_ARGS] = {0};
    for (uint32_t i = 0; i < args->len; ++i) {
        NativeKind kind = native_type(fl_vec_at(types, i));
        char target[96];
        if (kind == NATIVE_INVALID || kind == NATIVE_VOID) {
            snprintf(target, sizeof(target), "%s argument %u", name->data, (unsigned)i + 1);
            return ffi_error("FFISignatureError", target, "unsupported parameter type");
        }

        FLValue value = fl_vec_at(args, i);
        const char* error = argument_error(kind, value, &native_args[i]);
        if (error) {
            snprintf(target, sizeof(target), "argument %u: %s", (unsigned)i + 1, error);
            fl_arg_error("ffi-call", target);
            return fl_nil();
        }
        ffi_types[i] = ffi_native_type(kind);
        arg_ptrs[i] = &native_args[i];
        if (kind == NATIVE_STRING && value.tag == FL_STRING)
            strings[i] = (const FLString*)value.obj;
    }

    ffi_cif cif;
    if (ffi_prep_cif(&cif, FFI_DEFAULT_ABI, args->len,
                     ffi_native_type(result_kind), ffi_types) != FFI_OK)
        return ffi_error("FFISignatureError", name->data, "libffi rejected this ABI signature");

    LibraryHandle handle = load_library(path->data);
    char detail[384];
    NativeFunction function = lookup_symbol(handle, name->data, detail, sizeof(detail));
    if (!function) return ffi_error("FFISymbolError", name->data, detail);

    char* copies[MAX_FFI_ARGS] = {0};
    for (uint32_t i = 0; i < args->len; ++i) {
        if (!strings[i]) continue;
        size_t length = (size_t)strings[i]->len + 1;
        copies[i] = malloc(length);
        if (!copies[i]) {
            for (uint32_t j = 0; j < i; ++j) free(copies[j]);
            return ffi_error("MemoryError", name->data, "cannot copy string argument");
        }
        memcpy(copies[i], strings[i]->data, length);
        native_args[i].pointer = copies[i];
    }

    NativeValue result = {0};
    ffi_call(&cif, function, result_kind == NATIVE_VOID ? NULL : &result, arg_ptrs);
    /* A char* result can alias an input buffer. Copy it while those buffers live. */
    FLValue string_result = fl_nil();
    if (result_kind == NATIVE_STRING && result.pointer)
        string_result = fl_str_val(result.pointer);
    bool aliases_input = false;
    for (uint32_t i = 0; i < args->len; ++i) {
        if (!copies[i]) continue;
        if (result_kind == NATIVE_POINTER && result.pointer) {
            uintptr_t offset = (uintptr_t)result.pointer - (uintptr_t)copies[i];
            if (offset <= strings[i]->len) aliases_input = true;
        }
        free(copies[i]);
    }
    if (aliases_input)
        return ffi_error("FFIPointerError", name->data, "void* aliases a temporary string buffer");

    switch (result_kind) {
        case NATIVE_INT: return fl_int((int)result.signed_result);
        case NATIVE_FLOAT: return fl_float(result.single);
        case NATIVE_DOUBLE: return fl_float(result.real);
        case NATIVE_POINTER: return foreign_pointer(result.pointer);
        case NATIVE_STRING: return string_result;
        default: return fl_nil();
    }
}
