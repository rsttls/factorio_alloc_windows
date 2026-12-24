// Slot sizes per flag set. Run as size_classes SIZE=SLOT... with the slot that a
// request of SIZE bytes must get. Also checks that no request gets a smaller slot.
#include "common.h"

static size_t slot_of(size_t n) {
    void *p = HeapAlloc(heap, 0, n);
    REQUIRE(p, "HeapAlloc(%llu)", (ull)n);
    CHECK(((uintptr_t)p & (malloc_align_for(n) - 1)) == 0, "HeapAlloc(%llu) returned %p", (ull)n, p);
    size_t slot = HeapSize(heap, 0, p);
    HeapFree(heap, 0, p);
    return slot;
}

static NOINLINE void run(int argc, char **argv) {
    for (size_t n = 1; n <= 32832; n++) {
        size_t slot = slot_of(n);
        CHECK(slot >= n, "HeapAlloc(%llu) got %llu bytes", (ull)n, (ull)slot);
    }
    for (int i = 1; i < argc; i++) {
        ull size = 0, want = 0;
        REQUIRE(sscanf(argv[i], "%llu=%llu", &size, &want) == 2, "bad argument %s", argv[i]);
        ull slot = slot_of((size_t)size);
        CHECK(slot == want, "%llu bytes use a slot of %llu, expected %llu", size, slot, want);
    }
    heap_check("end");
}

int main(int argc, char **argv) {
    test_start();
    run(argc, argv);
    return test_finish("size_classes");
}
