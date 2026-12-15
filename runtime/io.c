#include "runtime.h"
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>

FLValue fl_bit_xor(FLValue a, FLValue b) { return fl_int(a.i ^ b.i); }
FLValue fl_bit_and(FLValue a, FLValue b) { return fl_int(a.i & b.i); }
FLValue fl_bit_or(FLValue a, FLValue b)  { return fl_int(a.i | b.i); }
FLValue fl_bit_shl(FLValue a, FLValue b) { return fl_int(a.i << b.i); }
FLValue fl_bit_shr(FLValue a, FLValue b) { return fl_int(a.i >> b.i); }

/* ── _fl_file_* — all.fl stdlib 래퍼용 ── */
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

const char* _strval(FLValue v) {
    if (v.tag == FL_STRING && v.obj) return ((FLString*)v.obj)->data;
    return "";
}

FLValue _fl_file_append(FLValue path, FLValue content) {
    FILE* f = fopen(_strval(path), "ab");
    if (!f) return fl_bool(false);
    const char* s = _strval(content);
    fwrite(s, 1, strlen(s), f); fclose(f);
    return fl_bool(true);
}
FLValue file_exists(FLValue path) {
    struct stat st; return fl_bool(stat(_strval(path), &st) == 0);
}
FLValue _fl_file_delete(FLValue path) { return fl_bool(remove(_strval(path)) == 0); }
FLValue _fl_file_copy(FLValue src, FLValue dst) {
    FILE* in = fopen(_strval(src), "rb"); if (!in) return fl_bool(false);
    FILE* out = fopen(_strval(dst), "wb"); if (!out) { fclose(in); return fl_bool(false); }
    char buf[8192]; size_t n;
    while ((n = fread(buf,1,sizeof(buf),in)) > 0) fwrite(buf,1,n,out);
    fclose(in); fclose(out); return fl_bool(true);
}
FLValue _fl_file_rename(FLValue old, FLValue nw) { return fl_bool(rename(_strval(old), _strval(nw)) == 0); }
FLValue _fl_file_size(FLValue path) {
    struct stat st; if (stat(_strval(path), &st) != 0) return fl_int(-1);
    return fl_int((int64_t)st.st_size);
}
FLValue _fl_file_modified(FLValue path) {
    struct stat st; if (stat(_strval(path), &st) != 0) return fl_int(0);
    return fl_int((int64_t)st.st_mtime * 1000);
}
FLValue _fl_file_mkdir(FLValue path) { return fl_bool(mkdir(_strval(path), 0755) == 0); }
FLValue _fl_file_rmdir(FLValue path) { return fl_bool(rmdir(_strval(path)) == 0); }
FLValue _fl_file_list(FLValue path) {
    DIR* d = opendir(_strval(path));
    FLValue r = fl_vec_new();
    if (!d) return r;
    struct dirent* e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name,".") && strcmp(e->d_name,".."))
            r = fl_vec_push(r, fl_str_val(e->d_name));
    }
    closedir(d); return r;
}
FLValue _fl_file_is_file(FLValue path) {
    struct stat st; if (stat(_strval(path), &st) != 0) return fl_bool(false);
    return fl_bool(S_ISREG(st.st_mode));
}
FLValue _fl_file_is_dir(FLValue path) {
    struct stat st; if (stat(_strval(path), &st) != 0) return fl_bool(false);
    return fl_bool(S_ISDIR(st.st_mode));
}

/* ── _fl_env_* ── */
#include <stdlib.h>
extern char** environ;

FLValue _fl_env_get(FLValue key) {
    const char* v = getenv(_strval(key));
    return v ? fl_str_val(v) : fl_nil();
}
FLValue _fl_env_set(FLValue key, FLValue val) {
    return fl_bool(setenv(_strval(key), _strval(val), 1) == 0);
}
FLValue _fl_env_all(void) {
    FLValue r = fl_map_new();
    if (!environ) return r;
    for (int i = 0; environ[i]; i++) {
        const char* e = environ[i];
        const char* eq = strchr(e, '=');
        if (!eq) continue;
        char key[256]; int klen = (int)(eq - e);
        if (klen >= 256) klen = 255;
        strncpy(key, e, klen); key[klen] = '\0';
        r = fl_map_set(r, fl_str_val(key), fl_str_val(eq + 1));
    }
    return r;
}

/* ── str_join ── */
FLValue str_join(FLValue sep, FLValue vec) {
    fl_expect_arg("str-join", 1, 's', sep);
    fl_expect_arg("str-join", 2, 'v', vec);
    return fl_join_strings("str-join", vec, sep);
}

/* ── _fl_process_* ── */
#include <signal.h>
#include <sys/wait.h>
