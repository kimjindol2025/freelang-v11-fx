#include <stddef.h>
#include <stdlib.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

static int state;
static char label[] = "ab";

EXPORT int fx_test_subtract(int left, int right) {
    return left - right;
}

EXPORT float fx_test_float(int left, float middle, double right) {
    return left + middle + (float)right;
}

EXPORT double fx_test_double(double left, int right) {
    return left / right;
}

EXPORT double fx_test_many(int a, int b, int c, int d, int e, int f, int g,
                           float h, double i) {
    return a + b + c + d + e + f + g + h + i;
}

EXPORT char* fx_test_edit(char* input) {
    if (!input) return NULL;
    if (*input) input[0] = 'X';
    return input;
}

EXPORT char* fx_test_label(void) { return label; }

EXPORT void fx_test_set(int value) {
    state = value;
    label[0] = 'z';
}

EXPORT void* fx_test_pointer(void) { return &state; }

EXPORT int fx_test_deref(void* pointer) { return pointer ? *(int*)pointer : -1; }

EXPORT void* fx_test_null(void) { return NULL; }

EXPORT void* fx_test_alias(char* input) { return input + 1; }

EXPORT void* fx_test_allocate(int value) {
    int* pointer = malloc(sizeof(*pointer));
    if (pointer) *pointer = value;
    return pointer;
}

EXPORT void fx_test_release(void* pointer) { free(pointer); }
