// A program that is not Factorio keeps its heap, until it calls fa_install_hooks.
// The exported functions work in both states. Run it without FA_FORCE_INIT.
#include "common.h"

enum { REQUEST = 600, SLOT = 704, COUNT = 1000 };

static size_t heap_size_of_new_block(void) {
    void *p = HeapAlloc(heap, 0, REQUEST);
    REQUIRE(p, "HeapAlloc");
    size_t size = HeapSize(heap, 0, p);
    HeapFree(heap, 0, p);
    return size;
}

static void test_exported_functions(void) {
    static void *v[COUNT];
    for (int i = 0; i < COUNT; i++) {
        v[i] = fa_malloc(REQUEST);
        REQUIRE(v[i], "fa_malloc");
        CHECK(fa_usable_size(v[i]) == SLOT && in_pool(v[i]), "block of fa_malloc is not from the pool");
        fill_pattern(v[i], REQUEST, (uint64_t)i);
    }
    for (int i = 0; i < COUNT; i++) {
        CHECK(check_pattern(v[i], REQUEST, (uint64_t)i) == SIZE_MAX, "content of block %d", i);
        fa_free(v[i]);
    }
}

static NOINLINE void run(void) {
    CHECK(heap_size_of_new_block() == REQUEST, "the heap of another program is replaced");
    test_exported_functions();
    void *old = HeapAlloc(heap, 0, REQUEST);
    REQUIRE(old, "HeapAlloc");
    fill_pattern(old, REQUEST, 7);

    fa_install_hooks();
    CHECK(heap_size_of_new_block() == SLOT, "fa_install_hooks does not replace the heap");
    CHECK(HeapSize(heap, 0, old) == REQUEST && check_pattern(old, REQUEST, 7) == SIZE_MAX, "block from before the hooks");
    CHECK(HeapFree(heap, 0, old), "free of a block from before the hooks");
    test_exported_functions();
    heap_check("end");
}

int main(void) {
    test_start();
    run();
    return test_finish("other_program");
}
