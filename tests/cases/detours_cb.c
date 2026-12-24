// The workers of FA_CB_OPT in all modes, with random batches and prefetch distances.
// Every item has to be updated once, in order within a claim and by the function of its
// class, and every claim is finished.
#include "common.h"
#include "cb_image.h"

#define TICK    0x1234567890abcdefULL
#define ITEMS   1500
#define THREADS 4

typedef struct {
    int      kind;   // class of the item, 0 for a finish
    void    *item;
    uint64_t start;
} Event;

// The game has an output of this size for every worker
typedef struct {
    Event *e;
    int    n;
    char   rest[CB_STRIDE - 16];
} Log;

typedef void (WINAPI *Worker)(void *manager, uint32_t worker);

static void   *items[ITEMS];
static int     kinds[ITEMS];
static Event   events[THREADS][ITEMS * 2];
static Worker  worker;
static uint8_t manager[512];

static void updated(void *item, uint64_t tick, Log *out, int kind) {
    CHECK(tick == TICK, "wrong tick");
    Event *e = &out->e[out->n++];
    e->kind = kind;
    e->item = item;
}

static void WINAPI update_lamp(void *item, uint64_t tick, Log *out) { updated(item, tick, out, 1); }
static void WINAPI update_combinator(void *item, uint64_t tick, Log *out) { updated(item, tick, out, 2); }
static void WINAPI update_foreign(void *item, uint64_t tick, Log *out) { updated(item, tick, out, 3); }

static void WINAPI finish(Log *out, size_t start) {
    Event *e = &out->e[out->n++];
    e->kind  = 0;
    e->start = start;
}

static DWORD WINAPI worker_thread(void *arg) {
    worker(manager, (uint32_t)(uintptr_t)arg);
    return 0;
}

static void run_worker(const CbVersion *v, Worker fn, uint32_t n, int batch, const char *what) {
    static Log logs[THREADS];
    static uint8_t seen[ITEMS];
    HANDLE th[MAX_THREADS];
    memset(logs, 0, sizeof(logs));
    memset(seen, 0, sizeof(seen));
    for (int i = 0; i < THREADS; i++) logs[i].e = events[i];
    memset(manager, 0xEE, sizeof(manager));
    cb_put64(manager + v->begin, (uint64_t)(uintptr_t)items);
    cb_put64(manager + v->begin + 8, (uint64_t)(uintptr_t)(items + n));
    cb_put64(manager + v->tick, TICK);
    cb_put64(manager + v->out, (uint64_t)(uintptr_t)logs);
    cb_put64(manager + v->atomic, 0);
    worker = fn;
    start_threads(th, THREADS, worker_thread, 0);
    join_threads(th, THREADS);

    uint32_t total = 0;
    for (int t = 0; t < THREADS; t++) {
        int k = 0;
        while (k < logs[t].n) {
            int first = k;
            while (k < logs[t].n && logs[t].e[k].kind) k++;
            CHECK(k < logs[t].n, "%s, items without a finish", what);
            if (k == logs[t].n) break;
            uint64_t start = logs[t].e[k].start;
            uint32_t want = start >= n ? 0 : n - start < (uint64_t)batch ? n - (uint32_t)start : (uint32_t)batch;
            CHECK(start % (uint64_t)batch == 0 && (uint32_t)(k - first) == want, "%s, %d items at %llu", what, k - first, (ull)start);
            for (int i = first; i < k; i++) {
                uint64_t at = start + (uint64_t)(i - first);
                CHECK(at < n && logs[t].e[i].item == items[at], "%s, wrong item at %llu", what, (ull)at);
                CHECK(at < n && logs[t].e[i].kind == kinds[at], "%s, function of another class at %llu", what, (ull)at);
                if (at < n) seen[at]++;
                total++;
            }
            k++;
        }
    }
    CHECK(total == n, "%s, %u of %u items", what, total, n);
    for (uint32_t i = 0; i < n; i++) CHECK(seen[i] == 1, "%s, item %u was updated %d times", what, i, seen[i]);
}

// Some lamps have one or both wires connected
static void make_items(const CbVersion *v, const CbImage *im, uint64_t *rng) {
    for (int i = 0; i < ITEMS; i++) {
        uint64_t r = rng_below(rng, 10);
        uint32_t offset = r < 7 ? v->offset : r < 9 ? 0x18 : 0;
        uint8_t *b = (uint8_t *)calloc(1, offset + 64U);
        REQUIRE(b, "no memory for an item");
        if (r < 7 && rng_below(rng, 2)) cb_put64(b + v->red, (uint64_t)(uintptr_t)calloc(1, 64));
        if (r < 7 && rng_below(rng, 2)) cb_put64(b + v->green, (uint64_t)(uintptr_t)calloc(1, 64));
        cb_put64(b + offset, (uint64_t)(uintptr_t)(r < 7 ? im->lamp : r < 9 ? im->combinator : im->foreign));
        kinds[i] = r < 7 ? 1 : r < 9 ? 2 : 3;
        items[i] = b + offset;
    }
}

static void test_version(const CbVersion *v, int runs, uint64_t *rng) {
    void *const update[3] = { (void *)update_lamp, (void *)update_combinator, (void *)update_foreign };
    CbImage im = cb_make_image(v, (void *)finish, update);
    REQUIRE(im.base, "no memory for the image");
    uintptr_t *entry = &im.manager[v->vt_idx], original = *entry;
    make_items(v, &im, rng);
    for (uint32_t n = 0; n < 70; n++) run_worker(v, (Worker)original, n, 8, "original");
    for (int i = 0; i < runs; i++) {
        char what[80];
        FaTestCb cb;
        memset(&cb, 0, sizeof(cb));
        cb.mode      = 1 + i % 3;
        cb.prefetchw = (i / 3) & 1;
        cb.batch     = (i % 5) ? 8 + (int)rng_below(rng, 121) : 64;
        cb.d1        = (i % 4) ? (int)rng_below(rng, 130) : 16;
        cb.d2        = (i % 4) ? (int)rng_below(rng, (uint64_t)cb.d1 + 1U) : 10;
        cb.d3        = (i % 4) ? (int)rng_below(rng, (uint64_t)cb.d2 + 1U) : 4;
        sprintf(what, "%s mode %d batch %d distances %d %d %d", v->name, cb.mode, cb.batch, cb.d1, cb.d2, cb.d3);
        *entry = original;
        fa_test_cb_start(im.base, &cb);
        REQUIRE(cb.installed && *entry != original, "%s was not installed", what);
        // Every small number of items, then random ones
        uint32_t n = i < 200 ? (uint32_t)i : (uint32_t)rng_below(rng, ITEMS + 1);
        run_worker(v, (Worker)*entry, n, cb.batch, what);
    }
}

static NOINLINE void run(int runs) {
    uint64_t rng = 1;
    REQUIRE(fa_test_cb_start, "needs the FA_TESTING build");
    for (int i = 0; i < 2; i++) test_version(&cb_versions[i], runs, &rng);
}

int main(int argc, char **argv) {
    test_start();
    run(argc > 1 ? atoi(argv[1]) : 400);
    return test_finish("detours_cb");
}
