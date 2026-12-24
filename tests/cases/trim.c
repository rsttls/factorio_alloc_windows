// Idle 4 KiB pages go back to Windows with FA_TRIM=1. Live blocks next to them, blocks
// allocated later and threads that allocate meanwhile must not notice.
// Run as trim 1, or as trim 0 when nothing may go back.
#include "common.h"

static void test_neighbours(int trims) {
    enum { COUNT = 9000, BYTES = 65000, KEEP = 300 };
    static void *v[COUNT];
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < COUNT; i++) {
            v[i] = HeapAlloc(heap, HEAP_ZERO_MEMORY, BYTES);
            REQUIRE(v[i], "HeapAlloc(%d)", BYTES);
            CHECK(is_zero(v[i], BYTES), "reused memory is not zero");
            fill_pattern(v[i], BYTES, (uint64_t)i);
        }
        uint64_t full = test_info().pool_committed;
        SetLastError(99);
        for (int i = 0; i < COUNT; i++) {
            if (i % KEEP) HeapFree(heap, 0, v[i]);
        }
        CHECK(GetLastError() == 99, "last error is %lu", GetLastError());
        uint64_t left = test_info().pool_committed;
        if (full) CHECK(trims ? left < full / 3 : left >= full, "%llu MiB of %llu are left", (ull)left >> 20, (ull)full >> 20);
        for (int i = 0; i < COUNT; i += KEEP) {
            CHECK(check_pattern(v[i], BYTES, (uint64_t)i) == SIZE_MAX, "neighbour of idle memory");
            HeapFree(heap, 0, v[i]);
        }
        heap_check("after a round");
    }
}

typedef struct {
    uint8_t *p;
    size_t   size;
    uint64_t seed;
} Block;

#define WORKERS 6
#define MAILBOX 2048
static Block *volatile mailbox[MAILBOX];
static volatile LONG   grow, stop_workers;

// Only some bytes, large blocks would take too long
static size_t sparse_step(const Block *b) { return 1 + b->size / 64; }

static Block *make_block(uint64_t *rng) {
    Block *b = (Block *)HeapAlloc(heap, 0, sizeof(Block));
    uint64_t r = rng_below(rng, 100);
    REQUIRE(b, "no memory for a block");
    b->size = 1 + rng_below(rng, r < 50 ? 2000 : r < 90 ? 40000 : 900000);
    b->seed = rng_next(rng);
    b->p = (uint8_t *)HeapAlloc(heap, HEAP_ZERO_MEMORY, b->size);
    REQUIRE(b->p, "no memory for %llu bytes", (ull)b->size);
    for (size_t i = 0; i < b->size; i += sparse_step(b)) {
        CHECK(b->p[i] == 0, "block of %llu bytes is not zero at %llu", (ull)b->size, (ull)i);
        b->p[i] = pattern_byte(b->seed, i);
    }
    return b;
}

static void drop_block(Block *b) {
    if (!b) return;
    for (size_t i = 0; i < b->size; i += sparse_step(b)) {
        CHECK(b->p[i] == pattern_byte(b->seed, i), "content of %p at %llu", (void *)b->p, (ull)i);
    }
    HeapFree(heap, 0, b->p);
    HeapFree(heap, 0, b);
}

// Puts a block into the mailbox and returns the one that was there
static Block *swap_block(Block *b, uint64_t *rng) {
    return (Block *)InterlockedExchangePointer((void *volatile *)&mailbox[rng_below(rng, MAILBOX)], b);
}

static DWORD WINAPI worker(void *arg) {
    enum { MAX = 2500 };
    uint64_t rng = (uint64_t)(uintptr_t)arg * 1000;
    Block **mine = (Block **)HeapAlloc(heap, 0, MAX * sizeof(Block *));
    int n = 0;
    REQUIRE(mine, "no memory for a worker");
    while (!stop_workers) {
        if ((rng_below(&rng, 8) != 0) == (grow != 0)) {
            if (n == MAX) continue;
            Block *b = make_block(&rng);
            if (rng_below(&rng, 4)) mine[n++] = b;
            else drop_block(swap_block(b, &rng));
        } else if (n > 0) {
            int k = (int)rng_below(&rng, (uint64_t)n);
            drop_block(mine[k]);
            mine[k] = mine[--n];
        } else {
            drop_block(swap_block(NULL, &rng));
        }
    }
    while (n > 0) drop_block(mine[--n]);
    HeapFree(heap, 0, mine);
    return 0;
}

// All threads grow and shrink together, so memory goes back while others allocate
static void test_threads(int trims) {
    HANDLE th[WORKERS];
    uint64_t top = 0, low = UINT64_MAX;
    start_threads(th, WORKERS, worker, 1);
    for (int i = 0; i < 16; i++) {
        InterlockedExchange(&grow, !(i & 1));
        Sleep(400);
        uint64_t c = test_info().pool_committed;
        if (i & 1) low = c < low ? c : low;
        else top = c > top ? c : top;
    }
    InterlockedExchange(&stop_workers, 1);
    join_threads(th, WORKERS);
    for (int i = 0; i < MAILBOX; i++) drop_block(mailbox[i]);
    uint64_t left = test_info().pool_committed;
    printf("trim: between %llu and %llu MiB with %d threads, %llu MiB at the end\n",
           (ull)low >> 20, (ull)top >> 20, WORKERS, (ull)left >> 20);
    // Large pages do not count as committed and never go back
    if (top && trims) CHECK(left < top / 2, "idle memory was not given back");
    heap_check("after threads");
}

static NOINLINE void run(int trims) {
    test_neighbours(trims);
    test_threads(trims);
}

int main(int argc, char **argv) {
    test_start();
    run(argc > 1 ? atoi(argv[1]) : 1);
    return test_finish("trim");
}
