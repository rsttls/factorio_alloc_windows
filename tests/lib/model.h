// Shadow model of live blocks for the randomized tests.
// Every block has an entry and is filled with a seeded pattern, which is checked before the
// block is freed or reallocated. All threads share the entries, so most blocks are freed by
// another thread than the one that allocated them.
#ifndef FA_TESTS_MODEL_H
#define FA_TESTS_MODEL_H

#include "common.h"

typedef struct {
    void         *p;
    size_t        size;
    uint64_t      seed;
    volatile LONG busy;
} Block;

#define MODEL_BLOCKS 4000
static Block model[MODEL_BLOCKS];

static inline size_t model_size(uint64_t *rng) {
    uint64_t r = rng_below(rng, 1000);
    if (r < 700) return 1 + rng_below(rng, 600);
    if (r < 900) return 1 + rng_below(rng, 9000);
    if (r < 985) return 1 + rng_below(rng, 40000);
    if (r < 998) return 1 + rng_below(rng, 400000);
    return 1 + rng_below(rng, 3000000);
}

static inline void model_verify(const Block *b, const char *where) {
    size_t bad = check_pattern(b->p, b->size, b->seed);
    CHECK(bad == SIZE_MAX, "%s, block %p of %llu bytes is wrong at %llu", where, b->p, (ull)b->size, (ull)bad);
}

static inline void model_step(Block *b, uint64_t *rng) {
    uint64_t r = rng_below(rng, 100);
    if (b->p && r < 55) {
        model_verify(b, "free");
        if (r < 30) HeapFree(heap, 0, b->p);
        else fa_free(b->p);
        b->p = NULL;
        return;
    }
    size_t size = model_size(rng), old = b->p ? b->size : 0, align = 1;
    int zero = 0;
    void *q;
    if (!b->p) {
        if (r < 40) q = HeapAlloc(heap, 0, size);
        else if (r < 80) { zero = 1; q = HeapAlloc(heap, HEAP_ZERO_MEMORY, size); }
        else { align = (size_t)1 << rng_below(rng, 18); q = fa_aligned_malloc(size, align); }
    } else {
        if (r < 75) { zero = 1; q = HeapReAlloc(heap, HEAP_ZERO_MEMORY, b->p, size); }
        else if (r < 90) q = HeapReAlloc(heap, 0, b->p, size);
        else { align = (size_t)1 << rng_below(rng, 18); q = fa_aligned_realloc(b->p, size, align); }
    }
    REQUIRE(q, "no memory for %llu bytes", (ull)size);
    CHECK(((uintptr_t)q & (align - 1)) == 0, "%p is not aligned to %llu", q, (ull)align);
    size_t keep = old < size ? old : size;
    size_t bad = check_pattern(q, keep, b->seed);
    CHECK(bad == SIZE_MAX, "realloc from %llu to %llu bytes lost data at %llu", (ull)old, (ull)size, (ull)bad);
    CHECK(!zero || is_zero((uint8_t *)q + keep, size - keep), "%llu bytes are not zero", (ull)(size - keep));
    b->p    = q;
    b->size = size;
    b->seed = rng_next(rng);
    fill_pattern(q, size, b->seed);
}

static inline void model_run(uint64_t seed, long ops) {
    uint64_t rng = seed;
    for (long i = 0; i < ops && !test_failures; i++) {
        Block *b = &model[rng_below(&rng, MODEL_BLOCKS)];
        if (InterlockedCompareExchange(&b->busy, 1, 0) != 0) continue;
        model_step(b, &rng);
        InterlockedExchange(&b->busy, 0);
    }
}

// Verifies and frees every block
static inline void model_free_all(void) {
    for (int i = 0; i < MODEL_BLOCKS; i++) {
        if (!model[i].p) continue;
        model_verify(&model[i], "final free");
        HeapFree(heap, 0, model[i].p);
        model[i].p = NULL;
    }
    heap_check("after final free");
    uint64_t left = test_info().os_count;
    CHECK(left == 0, "%llu blocks are left outside of the pool", (ull)left);
}

#endif
