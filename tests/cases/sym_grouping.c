// Grouping of call sites by the function around them. Run as sym_grouping 1 when the calls
// of one function have to share an arena, or 0 when every call has its own.
#include "common.h"

enum { COUNT = 200, SITES = 4 };

static volatile LONG never;

// Functions of the shape that the static CRT has
static NOINLINE void *base_malloc(size_t n) {
    for (;;) {
        void *p = HeapAlloc(heap, 0, n);
        if (p || !never) return p;
    }
}

static NOINLINE void *op_new(size_t n) {
    for (;;) {
        void *p = base_malloc(n);
        if (p) return p;
        if (!never) abort();
    }
}

static void *(*volatile by_jump)(size_t);

// Two calls in one function. The tag keeps the linker from merging the functions.
#define SITE(name, call, tag)                              \
    static NOINLINE void name(uint8_t **a, uint8_t **b) {  \
        uint8_t *p = (uint8_t *)call(160);                 \
        p[0] = tag;                                        \
        *a = p;                                            \
        p = (uint8_t *)call(160);                          \
        p[1] = tag;                                        \
        *b = p;                                            \
    }
SITE(site_belt, op_new, 3)
SITE(site_inserter, op_new, 5)
SITE(site_table, by_jump, 7)
SITE(site_string, by_jump, 9)

// Like _realloc_base, which jumps to its epilogue after it called _malloc_base
static void make_jump_wrapper(void) {
    static const uint8_t code[] = {
        0x48, 0x83, 0xec, 0x28, 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0,
        0xeb, 0x05, 0xb8, 0, 0, 0, 0, 0x48, 0x83, 0xc4, 0x28, 0xc3
    };
    static const uint8_t unwind[] = { 1, 4, 1, 0, 4, 0x42, 0, 0 };
    const DWORD entry[3] = { 0, sizeof(code), 64 };
    uint8_t *m = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    REQUIRE(m, "VirtualAlloc");
    uint64_t target = (uint64_t)(uintptr_t)base_malloc;
    memcpy(m, code, sizeof(code));
    memcpy(m + 6, &target, 8);
    memcpy(m + 64, unwind, sizeof(unwind));
    memcpy(m + 80, entry, sizeof(entry));
    REQUIRE(RtlAddFunctionTable((RUNTIME_FUNCTION *)(m + 80), 1, (DWORD64)(uintptr_t)m), "no function table");
    by_jump = (void *(*)(size_t))(uintptr_t)m;
}

static NOINLINE void run(int grouped) {
    static void (*const sites[SITES])(uint8_t **, uint8_t **) = { site_belt, site_inserter, site_table, site_string };
    static uint8_t *v[SITES][COUNT][2];
    int a[SITES][2];
    REQUIRE(fa_test_arena_of, "needs the FA_TESTING build");
    make_jump_wrapper();
    for (int i = 0; i < COUNT; i++) {
        for (int s = 0; s < SITES; s++) sites[s](&v[s][i][0], &v[s][i][1]);
    }
    for (int s = 0; s < SITES; s++) {
        for (int k = 0; k < 2; k++) a[s][k] = fa_test_arena_of(v[s][COUNT - 1][k]);
        CHECK((a[s][0] == a[s][1]) == grouped, "site %d uses the arenas %d and %d", s, a[s][0], a[s][1]);
        for (int k = 0; k < s; k++) CHECK(a[s][0] != a[k][0], "sites %d and %d share arena %d", s, k, a[s][0]);
    }
    heap_check("allocated");
    for (int s = 0; s < SITES; s++) {
        for (int i = 0; i < COUNT; i++) {
            HeapFree(heap, 0, v[s][i][0]);
            HeapFree(heap, 0, v[s][i][1]);
        }
    }
    heap_check("freed");
}

int main(int argc, char **argv) {
    test_start();
    run(argc > 1 ? atoi(argv[1]) : 1);
    return test_finish("sym_grouping");
}
