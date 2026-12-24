// The process ends while other threads allocate, one of them can hold any lock
#include "model.h"

static volatile LONG never;

static DWORD WINAPI worker(void *arg) {
    uint64_t rng = (uint64_t)(uintptr_t)arg;
    void *v[100] = { 0 };
    while (!never) {
        uint64_t i = rng_below(&rng, 100);
        if (v[i]) HeapFree(heap, 0, v[i]);
        v[i] = HeapAlloc(heap, 0, model_size(&rng));
    }
    return 0;
}

static NOINLINE void run(void) {
    HANDLE th[MAX_THREADS];
    start_threads(th, 6, worker, 1);
    Sleep(60);
}

int main(void) {
    test_start();
    run();
    return test_finish("process_exit");
}
