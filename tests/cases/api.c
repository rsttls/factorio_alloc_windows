// The heap functions of Windows, the CRT and the exports of the library
#include "common.h"

static void *early_heap, *early_crt;

// Blocks from before the hooks
static NOINLINE void allocate_early(void) {
    early_heap = HeapAlloc(GetProcessHeap(), 0, 1000);
    early_crt  = malloc(1000);
    REQUIRE(early_heap && early_crt, "no memory");
    fill_pattern(early_heap, 1000, 5);
    fill_pattern(early_crt, 1000, 6);
}

static void test_early_blocks(void) {
    CHECK(HeapSize(heap, 0, early_heap) == 1000, "size of a block from before the hooks");
    early_heap = HeapReAlloc(heap, 0, early_heap, 100000);
    CHECK(early_heap && check_pattern(early_heap, 1000, 5) == SIZE_MAX, "content of a block from before the hooks");
    HeapFree(heap, 0, early_heap);
    early_crt = realloc(early_crt, 5000);
    CHECK(early_crt && check_pattern(early_crt, 1000, 6) == SIZE_MAX, "content of an early malloc");
    free(early_crt);
}

static void test_sizes(void) {
    SetLastError(4321);
    for (size_t n = 0; n <= 3000000; n += (n < 4200) ? 1 : (n < 70000) ? 331 : 600011) {
        void *p = HeapAlloc(heap, 0, n), *q = HeapAlloc(heap, HEAP_ZERO_MEMORY, n);
        REQUIRE(p && q && p != q, "HeapAlloc(%llu)", (ull)n);
        CHECK(in_pool(p) && in_pool(q), "block of %llu bytes is not from the pool", (ull)n);
        CHECK(((uintptr_t)p & (malloc_align_for(n) - 1)) == 0, "HeapAlloc(%llu) returned %p", (ull)n, p);
        size_t slot = HeapSize(heap, 0, p);
        CHECK(slot >= n && slot != (size_t)-1, "HeapSize %llu of %llu", (ull)slot, (ull)n);
        CHECK(is_zero(q, n), "zeroed block of %llu", (ull)n);
        memset(p, 0xc3, n);
        memset(q, 0xc3, n);
        CHECK(HeapFree(heap, 0, p) && HeapFree(heap, 0, q), "HeapFree of %llu", (ull)n);
        void *z = calloc(n ? n : 1, 1);
        CHECK(z && is_zero(z, n), "calloc(%llu)", (ull)n);
        free(z);
    }
    CHECK(GetLastError() == 4321, "last error is %lu", GetLastError());
    CHECK(HeapFree(heap, 0, NULL), "HeapFree of NULL");
    free(NULL);
}

static void test_realloc(void) {
    static const size_t sizes[] = { 1, 24, 200, 1000, 5000, 33000, 70000, 300000, 2500000 };
    enum { N = sizeof(sizes) / sizeof(sizes[0]) };
    for (int a = 0; a < N; a++) {
        for (int b = 0; b < N; b++) {
            size_t from = sizes[a], to = sizes[b], keep = from < to ? from : to;
            uint64_t seed = (uint64_t)(a * N + b);
            void *p = HeapAlloc(heap, HEAP_ZERO_MEMORY, from);
            REQUIRE(p, "HeapAlloc(%llu)", (ull)from);
            fill_pattern(p, from, seed);
            void *q = HeapReAlloc(heap, HEAP_REALLOC_IN_PLACE_ONLY, p, to);
            CHECK(q == NULL || q == p, "block was moved from %p to %p", p, q);
            if (q) p = HeapReAlloc(heap, 0, p, from);
            CHECK(check_pattern(p, q ? keep : from, seed) == SIZE_MAX, "%llu to %llu in place", (ull)from, (ull)to);
            fill_pattern(p, from, seed);
            q = HeapReAlloc(heap, HEAP_ZERO_MEMORY, p, to);
            REQUIRE(q, "HeapReAlloc(%llu to %llu)", (ull)from, (ull)to);
            CHECK(check_pattern(q, keep, seed) == SIZE_MAX, "content, %llu to %llu", (ull)from, (ull)to);
            CHECK(is_zero((uint8_t *)q + keep, to - keep), "new part, %llu to %llu", (ull)from, (ull)to);
            HeapFree(heap, 0, q);
        }
    }
    if (!fa_test_info) return;
    void *big = HeapAlloc(heap, 0, 64U << 20);
    uint64_t before = test_info().pool_live_pages;
    big = HeapReAlloc(heap, 0, big, 100000);
    CHECK(test_info().pool_live_pages + 1000U < before, "a smaller block keeps %llu pages", (ull)test_info().pool_live_pages);
    HeapFree(heap, 0, big);
}

static void test_failures_of_calls(void) {
    volatile size_t huge = (size_t)-64, half = (size_t)-1 / 2;
    void *volatile none = malloc(huge);
    CHECK(none == NULL, "malloc of an impossible size");
    none = calloc(half, 4);
    CHECK(none == NULL, "overflow in calloc");
    CHECK(HeapAlloc(heap, 0, huge) == NULL, "HeapAlloc of an impossible size");
    CHECK(fa_malloc(huge) == NULL, "fa_malloc of an impossible size");
    CHECK(fa_calloc(half, 4) == NULL, "overflow in fa_calloc");
}

static void test_private_heap(void) {
    HANDLE own = HeapCreate(0, 0, 0);
    void *p = HeapAlloc(own, 0, 100);
    CHECK(p && (!fa_test_arena_of || !in_pool(p)), "a private heap keeps its memory");
    CHECK(HeapSize(own, 0, p) == 100 && HeapFree(own, 0, p) && HeapDestroy(own), "private heap");
}

static void test_exports(void) {
    for (size_t align = 1; align <= (1U << 20); align *= 2) {
        for (size_t n = 1; n < 200000; n = n * 5 + 3) {
            void *p = fa_aligned_malloc(n, align);
            REQUIRE(p, "fa_aligned_malloc(%llu, %llu)", (ull)n, (ull)align);
            CHECK(((uintptr_t)p & (align - 1)) == 0 && fa_usable_size(p) >= n, "%llu bytes aligned to %llu", (ull)n, (ull)align);
            fill_pattern(p, n, 9);
            p = fa_aligned_realloc(p, n * 3, align);
            CHECK(p && ((uintptr_t)p & (align - 1)) == 0 && check_pattern(p, n, 9) == SIZE_MAX, "fa_aligned_realloc");
            fa_free(p);
        }
    }
    void *r = fa_recalloc(NULL, 100, 1);
    fill_pattern(r, 100, 3);
    r = fa_recalloc(r, 5000, 2);
    CHECK(r && check_pattern(r, 100, 3) == SIZE_MAX && is_zero((uint8_t *)r + 100, 9900), "fa_recalloc");
    fa_free(r);
}

static void test_crt(void) {
    void *p = _aligned_malloc(1000, 4096);
    CHECK(p && ((uintptr_t)p & 4095U) == 0, "_aligned_malloc");
    _aligned_free(p);
    char *s = _strdup("factorio");
    CHECK(s && strcmp(s, "factorio") == 0, "_strdup");
    free(s);
}

static NOINLINE void run(void) {
    test_early_blocks();
    test_sizes();
    test_realloc();
    test_failures_of_calls();
    test_private_heap();
    test_exports();
    test_crt();
    heap_check("end");
}

int main(void) {
    allocate_early();
    test_start();
    run();
    return test_finish("api");
}
