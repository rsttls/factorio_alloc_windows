// Many short lived threads must not leave pages behind
#include "common.h"

static DWORD WINAPI short_worker(void *arg) {
    uint64_t rng = (uint64_t)(uintptr_t)arg;
    void *v[64];
    for (int r = 0; r < 4; r++) {
        for (int i = 0; i < 64; i++) {
            v[i] = HeapAlloc(heap, 0, 1 + rng_below(&rng, 3000));
            REQUIRE(v[i], "HeapAlloc on a short lived thread");
        }
        for (int i = 0; i < 64; i++) HeapFree(heap, 0, v[i]);
    }
    return 0;
}

static NOINLINE void run(int threads) {
    enum { PARALLEL = 24, WARM_UP = 30 };
    HANDLE th[MAX_THREADS];
    FaTestInfo before = test_info();
    for (int r = 0; r < threads / PARALLEL; r++) {
        start_threads(th, PARALLEL, short_worker, (uintptr_t)r * 100U + 1U);
        join_threads(th, PARALLEL);
        if (r == WARM_UP) before = test_info();
    }
    FaTestInfo after = test_info();
    CHECK(after.pool_live_pages <= before.pool_live_pages + 64U, "threads leave pages behind, %llu and %llu",
          (ull)before.pool_live_pages, (ull)after.pool_live_pages);
    heap_check("after churn");
}

int main(int argc, char **argv) {
    test_start();
    run(argc > 1 ? atoi(argv[1]) : 3600);
    return test_finish("thread_churn");
}
