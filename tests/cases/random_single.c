// Randomized single thread test against the shadow model.
// Run as random_single [seed] [ops]. The same seed reproduces a failure.
#include "model.h"

static NOINLINE void run(uint64_t seed, long ops) {
    enum { CHECKS = 10 };
    for (uint64_t i = 0; i < CHECKS; i++) {
        model_run(seed * CHECKS + i, ops / CHECKS);
        heap_check("periodic");
    }
    model_free_all();
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 1;
    long ops = argc > 2 ? atol(argv[2]) : 200000;
    test_start();
    run(seed, ops);
    if (test_failures) printf("reproduce with random_single %llu %ld\n", (ull)seed, ops);
    return test_finish("random_single");
}
