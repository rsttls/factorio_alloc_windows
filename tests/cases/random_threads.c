// Randomized multi thread test against the shared shadow model
// Usage random_threads [seed] [rounds] [threads] [ops per thread per round]
// The main thread takes part, it has no magazines. Threads are recreated every round,
// so their magazines get flushed.
#include "model.h"

static uint64_t round_seed;
static long     round_ops;

static DWORD WINAPI worker(void *arg) {
    model_run(round_seed + (uint64_t)(uintptr_t)arg, round_ops);
    return 0;
}

static NOINLINE void run(uint64_t seed, int rounds, int threads) {
    HANDLE th[MAX_THREADS];
    for (int r = 0; r < rounds && !test_failures; r++) {
        round_seed = (seed * 1000 + (uint64_t)r) * MAX_THREADS;
        start_threads(th, threads, worker, 1);
        worker(NULL);
        join_threads(th, threads);
        heap_check("after round");
    }
    model_free_all();
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 1;
    int rounds  = argc > 2 ? atoi(argv[2]) : 3;
    int threads = argc > 3 ? atoi(argv[3]) : 6;
    round_ops   = argc > 4 ? atol(argv[4]) : 60000;
    test_start();
    run(seed, rounds, threads);
    if (test_failures) printf("reproduce with random_threads %llu %d %d %ld\n", (ull)seed, rounds, threads, round_ops);
    return test_finish("random_threads");
}
