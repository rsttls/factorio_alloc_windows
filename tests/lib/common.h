// Shared test helpers
// A test loads the library that FA_TEST_LIB names. The fa_test_* functions exist only in
// fa_testing.c, their checks are skipped against a release build.
#ifndef FA_TESTS_COMMON_H
#define FA_TESTS_COMMON_H

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define _CRT_NONSTDC_NO_WARNINGS
#include <windows.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fa_test_api.h"

#define NOINLINE __declspec(noinline)

typedef unsigned long long ull;

// Worker threads fail checks concurrently, so it is only touched atomically
static volatile LONG test_failures;

#define CHECK(cond, ...)                                             \
    do {                                                             \
        if (!(cond) && InterlockedIncrement(&test_failures) <= 30) { \
            printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond);  \
            printf(__VA_ARGS__);                                     \
            printf("\n");                                            \
        }                                                            \
    } while (0)

// Evaluates cond exactly once, so it may contain the allocation itself
#define REQUIRE(cond, ...)                                           \
    do {                                                             \
        if (!(cond)) {                                               \
            printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond);  \
            printf(__VA_ARGS__);                                     \
            printf("\naborting test after fatal check\n");           \
            TerminateProcess(GetCurrentProcess(), 1);                \
        }                                                            \
    } while (0)

static HMODULE test_lib;
static HANDLE  heap;
static int     test_allow_8b;
static void  *(__cdecl *fa_malloc)(size_t size);
static void  *(__cdecl *fa_calloc)(size_t n, size_t size);
static void  *(__cdecl *fa_recalloc)(void *p, size_t n, size_t size);
static void  *(__cdecl *fa_aligned_malloc)(size_t size, size_t align);
static void  *(__cdecl *fa_aligned_realloc)(void *p, size_t size, size_t align);
static void   (__cdecl *fa_free)(void *p);
static size_t (__cdecl *fa_usable_size)(void *p);
static void   (__cdecl *fa_install_hooks)(void);
static void     (__cdecl *fa_test_info)(FaTestInfo *out);
static int      (__cdecl *fa_test_arena_of)(const void *p);
static uint32_t (__cdecl *fa_test_check_heap)(void);
static void     (__cdecl *fa_test_cb_start)(void *image, FaTestCb *cb);

static inline int env_int(const char *name, int def) {
    const char *v = getenv(name);
    return (v && *v) ? atoi(v) : def;
}

static inline void test_find(void *fn, const char *name, int required) {
    FARPROC f = GetProcAddress(test_lib, name);
    REQUIRE(f || !required, "%s is not exported", name);
    memcpy(fn, &f, sizeof(f));
}

// Loads the library. A compiler may read the address of an imported function once and before
// this call, so main allocates nothing and the test itself is a NOINLINE function.
static NOINLINE void test_start(void) {
    char name[MAX_PATH] = "fa_test.dll";
    setvbuf(stdout, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    GetEnvironmentVariableA("FA_TEST_LIB", name, sizeof(name));
    test_lib = LoadLibraryA(name);
    REQUIRE(test_lib, "cannot load %s, error %lu", name, GetLastError());
    heap = GetProcessHeap();
    test_allow_8b = env_int("FA_ALLOW_8B", 0) == 1;
    test_find(&fa_malloc, "fa_malloc", 1);
    test_find(&fa_calloc, "fa_calloc", 1);
    test_find(&fa_recalloc, "fa_recalloc", 1);
    test_find(&fa_aligned_malloc, "fa_aligned_malloc", 1);
    test_find(&fa_aligned_realloc, "fa_aligned_realloc", 1);
    test_find(&fa_free, "fa_free", 1);
    test_find(&fa_usable_size, "fa_usable_size", 1);
    test_find(&fa_install_hooks, "fa_install_hooks", 1);
    test_find(&fa_test_info, "fa_test_info", 0);
    test_find(&fa_test_arena_of, "fa_test_arena_of", 0);
    test_find(&fa_test_check_heap, "fa_test_check_heap", 0);
    test_find(&fa_test_cb_start, "fa_test_cb_start", 0);
}

static inline int test_finish(const char *name) {
    if (!fa_test_check_heap) printf("%s: note, library built without FA_TESTING, invariant checks skipped\n", name);
    if (test_failures) {
        printf("%s: %ld check(s) failed\n", name, test_failures);
        return 1;
    }
    printf("%s: ok\n", name);
    return 0;
}

static inline void heap_check(const char *where) {
    if (!fa_test_check_heap) return;
    uint32_t errs = fa_test_check_heap();
    CHECK(errs == 0, "heap invariants broken at %s (%u errors)", where, errs);
}

static inline FaTestInfo test_info(void) {
    FaTestInfo info;
    memset(&info, 0, sizeof(info));
    if (fa_test_info) fa_test_info(&info);
    return info;
}

// FA_ALLOW_8B=1 puts requests up to 8 B into 8 B slots, larger ones stay 16 B aligned
static inline size_t malloc_align_for(size_t size) {
    return size <= 8 && test_allow_8b ? 8 : 16;
}

// A release build cannot tell
static inline int in_pool(const void *p) {
    return !fa_test_arena_of || fa_test_arena_of(p) != -2;
}

// splitmix64
static inline uint64_t rng_next(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static inline uint64_t rng_below(uint64_t *s, uint64_t n) {
    return n ? rng_next(s) % n : 0;
}

static inline uint64_t pattern_word(uint64_t seed, size_t word_index) {
    return (seed ^ ((uint64_t)word_index * 0x9E3779B97F4A7C15ULL)) | 1ULL;
}

static inline uint8_t pattern_byte(uint64_t seed, size_t i) {
    return (uint8_t)(pattern_word(seed, i / 8) >> (i % 8 * 8));
}

static inline void fill_pattern(void *p, size_t n, uint64_t seed) {
    uint8_t *b = (uint8_t *)p;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v = pattern_word(seed, i / 8);
        memcpy(b + i, &v, 8);
    }
    for (; i < n; i++) b[i] = pattern_byte(seed, i);
}

// Returns the offset of the first wrong byte, or SIZE_MAX when the block is intact
static inline size_t check_pattern(const void *p, size_t n, uint64_t seed) {
    const uint8_t *b = (const uint8_t *)p;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, b + i, 8);
        if (v != pattern_word(seed, i / 8)) break;
    }
    for (; i < n; i++) {
        if (b[i] != pattern_byte(seed, i)) return i;
    }
    return SIZE_MAX;
}

static inline int is_zero(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) {
        if (b[i]) return 0;
    }
    return 1;
}

#define MAX_THREADS 32

static inline void start_threads(HANDLE *th, int n, LPTHREAD_START_ROUTINE fn, uintptr_t first_arg) {
    REQUIRE(n <= MAX_THREADS, "%d threads", n);
    for (int t = 0; t < n; t++) {
        th[t] = CreateThread(NULL, 0, fn, (void *)(first_arg + (uintptr_t)t), 0, NULL);
        REQUIRE(th[t], "CreateThread, error %lu", GetLastError());
    }
}

static inline void join_threads(HANDLE *th, int n) {
    for (int t = 0; t < n; t++) {
        WaitForSingleObject(th[t], INFINITE);
        CloseHandle(th[t]);
    }
}

#endif
