// Verifies Win64 caller unwrapping across hook entry points (including Clang/Zig
// builds without -fms-extensions) and tests fa_parse_self_unwind_info directly.
#include "common.h"

enum { COUNT = 200 };

static void *(__cdecl *fn_fa_realloc)(void *p, size_t size);
static int   (__cdecl *fn_fa_test_self_unwind)(uint64_t img_base, const void *rf,
                                               int *out_use_bp, int64_t *out_bytes);

static LPVOID (WINAPI *wrap_heap)(HANDLE, DWORD, SIZE_T);
static LPVOID (WINAPI *wrap_new)(HANDLE, DWORD, SIZE_T);
static void  *(__cdecl *wrap_fa_malloc)(size_t);
static void  *(__cdecl *wrap_fa_calloc)(size_t, size_t);
static void  *(__cdecl *wrap_fa_realloc)(void *, size_t);
static void  *(__cdecl *wrap_fa_aligned_malloc)(size_t, size_t);

// Builds a synthetic frameless Win64 wrapper in RWX memory and registers its .pdata entry.
// If pattern1 is 0, emits Pattern 2 (immediate epilogue); if 1, emits Pattern 1 (test rax,rax; jne).
static void *make_wrapper(void *target, int pattern1) {
    static const uint8_t pat2[] = {
        0x48, 0x83, 0xec, 0x28,                         // sub rsp, 0x28
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,             // mov rax, imm64
        0xff, 0xd0,                                     // call rax
        0x48, 0x83, 0xc4, 0x28,                         // add rsp, 0x28
        0xc3                                            // ret
    };
    static const uint8_t pat1[] = {
        0x48, 0x83, 0xec, 0x28,                         // sub rsp, 0x28
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,             // mov rax, imm64
        0xff, 0xd0,                                     // call rax
        0x48, 0x85, 0xc0,                               // test rax, rax
        0x75, 0x02,                                     // jne +2
        0x0f, 0x0b,                                     // ud2
        0x48, 0x83, 0xc4, 0x28,                         // add rsp, 0x28
        0xc3                                            // ret
    };
    static const uint8_t unwind[] = { 1, 4, 1, 0, 4, 0x42, 0, 0 };
    const uint8_t *code = pattern1 ? pat1 : pat2;
    size_t code_len = pattern1 ? sizeof(pat1) : sizeof(pat2);
    DWORD entry[3] = { 0, (DWORD)code_len, 64 };
    uint64_t t = (uint64_t)(uintptr_t)target;
    uint8_t *m = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    REQUIRE(m, "VirtualAlloc");
    memcpy(m, code, code_len);
    memcpy(m + 6, &t, 8);
    memcpy(m + 64, unwind, sizeof(unwind));
    memcpy(m + 80, entry, sizeof(entry));
    REQUIRE(RtlAddFunctionTable((RUNTIME_FUNCTION *)(m + 80), 1, (DWORD64)(uintptr_t)m), "RtlAddFunctionTable");
    return m;
}

#define DEFINE_SITE_PAIR(name, call_expr, tag_a, tag_b)                \
    static NOINLINE void name##_a(uint8_t **out) {                     \
        for (int i = 0; i < COUNT; i++) {                              \
            uint8_t *p = (uint8_t *)(call_expr);                       \
            REQUIRE(p, #name "_a alloc");                              \
            p[0] = (tag_a);                                            \
            out[i] = p;                                                \
        }                                                              \
    }                                                                  \
    static NOINLINE void name##_b(uint8_t **out) {                     \
        for (int i = 0; i < COUNT; i++) {                              \
            uint8_t *p = (uint8_t *)(call_expr);                       \
            REQUIRE(p, #name "_b alloc");                              \
            p[1] = (tag_b);                                            \
            out[i] = p;                                                \
        }                                                              \
    }

DEFINE_SITE_PAIR(site_heap,    wrap_new(heap, 0, 160),          1,  2)
DEFINE_SITE_PAIR(site_malloc,  wrap_fa_malloc(160),             3,  4)
DEFINE_SITE_PAIR(site_calloc,  wrap_fa_calloc(1, 160),          5,  6)
DEFINE_SITE_PAIR(site_realloc, wrap_fa_realloc(NULL, 160),      7,  8)
DEFINE_SITE_PAIR(site_aligned, wrap_fa_aligned_malloc(160, 16), 9, 10)

static void check_pair(const char *label, uint8_t **pa, uint8_t **pb) {
    int a = fa_test_arena_of(pa[COUNT - 1]);
    int b = fa_test_arena_of(pb[COUNT - 1]);
    CHECK(a >= 0 && b >= 0, "%s: expected pool arenas, got %d and %d", label, a, b);
    CHECK(a != b, "%s: distinct callers share arena %d", label, a);
}

static NOINLINE void run_end_to_end(void) {
    static uint8_t *buf[5][2][COUNT];
    REQUIRE(fa_test_arena_of, "needs the FA_TESTING build");

    wrap_heap              = (LPVOID (WINAPI *)(HANDLE, DWORD, SIZE_T))(uintptr_t)make_wrapper((void *)(uintptr_t)HeapAlloc, 0);
    wrap_new               = (LPVOID (WINAPI *)(HANDLE, DWORD, SIZE_T))(uintptr_t)make_wrapper((void *)(uintptr_t)wrap_heap, 1);
    wrap_fa_malloc         = (void  *(__cdecl *)(size_t))(uintptr_t)make_wrapper((void *)(uintptr_t)fa_malloc, 0);
    wrap_fa_calloc         = (void  *(__cdecl *)(size_t, size_t))(uintptr_t)make_wrapper((void *)(uintptr_t)fa_calloc, 0);
    wrap_fa_realloc        = (void  *(__cdecl *)(void *, size_t))(uintptr_t)make_wrapper((void *)(uintptr_t)fn_fa_realloc, 0);
    wrap_fa_aligned_malloc = (void  *(__cdecl *)(size_t, size_t))(uintptr_t)make_wrapper((void *)(uintptr_t)fa_aligned_malloc, 0);

    site_heap_a(buf[0][0]);    site_heap_b(buf[0][1]);
    site_malloc_a(buf[1][0]);  site_malloc_b(buf[1][1]);
    site_calloc_a(buf[2][0]);  site_calloc_b(buf[2][1]);
    site_realloc_a(buf[3][0]); site_realloc_b(buf[3][1]);
    site_aligned_a(buf[4][0]); site_aligned_b(buf[4][1]);

    check_pair("HeapAlloc",         buf[0][0], buf[0][1]);
    check_pair("fa_malloc",         buf[1][0], buf[1][1]);
    check_pair("fa_calloc",         buf[2][0], buf[2][1]);
    check_pair("fa_realloc",        buf[3][0], buf[3][1]);
    check_pair("fa_aligned_malloc", buf[4][0], buf[4][1]);

    heap_check("allocated");
    for (int i = 0; i < COUNT; i++) {
        HeapFree(heap, 0, buf[0][0][i]);
        HeapFree(heap, 0, buf[0][1][i]);
        for (int k = 1; k < 5; k++) {
            fa_free(buf[k][0][i]);
            fa_free(buf[k][1][i]);
        }
    }
    heap_check("freed");
}

static uint16_t uw_code(uint8_t off, uint8_t op, uint8_t info) {
    return (uint16_t)off | ((uint16_t)(op & 0xFU) << 8) | ((uint16_t)(info & 0xFU) << 12);
}

static void check_unwind(const char *label, const uint32_t *img, uint32_t rf_off,
                         int exp_ok, int exp_bp, int64_t exp_bytes) {
    int use_bp = -1;
    int64_t bytes = -1;
    int ok = fn_fa_test_self_unwind((uint64_t)(uintptr_t)img, (const uint8_t *)img + rf_off,
                                    &use_bp, &bytes);
    CHECK(ok == exp_ok, "%s: expected ok=%d got %d", label, exp_ok, ok);
    if (exp_ok && ok) {
        CHECK(use_bp == exp_bp, "%s: expected use_bp=%d got %d", label, exp_bp, use_bp);
        CHECK(bytes == exp_bytes, "%s: expected bytes=%lld got %lld",
              label, (long long)exp_bytes, (long long)bytes);
    }
}

static NOINLINE void run_unwind_unit(void) {
    uint32_t img[128];
    uint8_t *b = (uint8_t *)img;
    uint16_t *u;
    DWORD *rf;

    // 1. Clang SEH fa_malloc-style: SET_FPREG(RBP, 96B) + ALLOC_SMALL(104B) + 8x PUSH_NONVOL (64B) -> RBP+72
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 1; b[17] = 16; b[18] = 10; b[19] = (uint8_t)(5 | (6 << 4));
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(16, 3, 0);  // SET_FPREG
    u[1] = uw_code(12, 2, 12); // ALLOC_SMALL: 12*8+8 = 104
    for (int i = 0; i < 8; i++) u[2 + i] = uw_code((uint8_t)(8 - i), 0, (uint8_t)i);
    check_unwind("clang_seh_malloc", img, 0, 1, 1, 72);

    // 2. Clang SEH ALLOC_LARGE(info=0): SET_FPREG(RBP, 128B) + ALLOC_LARGE(27*8=216B) + 2x PUSH_NONVOL -> RBP+104
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 1; b[17] = 16; b[18] = 5; b[19] = (uint8_t)(5 | (8 << 4));
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(16, 3, 0);
    u[1] = uw_code(12, 1, 0); u[2] = 27;
    u[3] = uw_code(4, 0, 3);
    u[4] = uw_code(2, 0, 5);
    check_unwind("clang_seh_alloc_large_0", img, 0, 1, 1, 104);

    // 3. Clang SEH ALLOC_LARGE(info=1): SET_FPREG(RBP, 160B) + ALLOC_LARGE(512B) + 1x PUSH_NONVOL -> RBP+360
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 1; b[17] = 16; b[18] = 5; b[19] = (uint8_t)(5 | (10 << 4));
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(16, 3, 0);
    u[1] = uw_code(12, 1, 1); u[2] = 512; u[3] = 0;
    u[4] = uw_code(2, 0, 5);
    check_unwind("clang_seh_alloc_large_1", img, 0, 1, 1, 360);

    // 4. GCC-style prologue: ALLOC_SMALL(64B) + PUSH_NONVOL before SET_FPREG(RBP, 0), then PUSH_NONVOL -> RBP+8
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 1; b[17] = 16; b[18] = 4; b[19] = 5;
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(12, 2, 7); // 64B (reset by SET_FPREG)
    u[1] = uw_code(8, 0, 3);  // 8B  (reset by SET_FPREG)
    u[2] = uw_code(4, 3, 0);  // SET_FPREG -> bytes = 0
    u[3] = uw_code(1, 0, 5);  // PUSH RBP -> bytes = 8
    check_unwind("gcc_set_fpreg_reset", img, 0, 1, 1, 8);

    // 5. Frameless v2: EPILOG + SAVE_XMM128 + SAVE_NONVOL + ALLOC_SMALL(56B) + 3x PUSH_NONVOL -> RSP+80
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 2; b[17] = 16; b[18] = 10; b[19] = 0;
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(16, 6, 0); u[1] = 0; // EPILOG (2 slots)
    u[2] = uw_code(12, 8, 6); u[3] = 2; // SAVE_XMM128 (2 slots)
    u[4] = uw_code(10, 4, 3); u[5] = 4; // SAVE_NONVOL (2 slots)
    u[6] = uw_code(8, 2, 6);            // ALLOC_SMALL: 6*8+8 = 56
    u[7] = uw_code(4, 0, 3);
    u[8] = uw_code(2, 0, 6);
    u[9] = uw_code(1, 0, 7);
    check_unwind("frameless_v2", img, 0, 1, 0, 80);

    // 6. Chained RUNTIME_FUNCTION: primary SET_FPREG(RBP, 64B) + ALLOC_SMALL(80B) -> secondary 2x PUSH -> RBP+32
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = (uint8_t)(1 | (0x04 << 3)); // Version=1, Flags=CHAININFO
    b[17] = 16; b[18] = 2; b[19] = (uint8_t)(5 | (4 << 4));
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(12, 3, 0); // SET_FPREG -> -64
    u[1] = uw_code(8, 2, 9);  // ALLOC_SMALL: 9*8+8 = 80
    rf = (DWORD *)(b + 24); rf[0] = 0; rf[1] = 8; rf[2] = 48;
    b[48] = 1; b[49] = 4; b[50] = 2; b[51] = 0;
    u = (uint16_t *)(b + 52);
    u[0] = uw_code(2, 0, 3);
    u[1] = uw_code(1, 0, 5);
    check_unwind("chained_info", img, 0, 1, 1, 32);

    // 7. Negative cases
    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 1; b[17] = 16; b[18] = 1; b[19] = 3; // non-RBP FrameRegister
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(4, 3, 0);
    check_unwind("neg_non_rbp_fpreg", img, 0, 0, 0, 0);

    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 0; // Version=0
    check_unwind("neg_version_0", img, 0, 0, 0, 0);

    memset(img, 0, sizeof(img));
    rf = (DWORD *)b; rf[0] = 0; rf[1] = 16; rf[2] = 16;
    b[16] = 1; b[17] = 16; b[18] = 1; b[19] = 0; // truncated ALLOC_LARGE(info=0)
    u = (uint16_t *)(b + 20);
    u[0] = uw_code(4, 1, 0);
    check_unwind("neg_truncated_alloc_large", img, 0, 0, 0, 0);
}

int main(void) {
    test_start();
    test_find(&fn_fa_realloc, "fa_realloc", 1);
    test_find(&fn_fa_test_self_unwind, "fa_test_self_unwind", 1);
    run_end_to_end();
    run_unwind_unit();
    return test_finish("unwrap_caller");
}
