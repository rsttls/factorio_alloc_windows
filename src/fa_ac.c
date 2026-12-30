// Win64 2.1.28 AUSLBlendData::prepareBlend. Both angle-cost arrays
// are sized from R14. The selector only visits the first K rows of either
// array. Its minimum adjustment cannot increase the winning index unless
// minimum is zero. Keep both allocators, the selector and the frees native.
#include <math.h>

static int cfg_ac_blend, ac_blend_active;
static uint64_t ac_rows_saved;

static int ac_segments(uint32_t length, uint32_t step, size_t *count) {
    if (step < 0x35800000U || step > 0x49800000U ||
        length > 0x49800000U || (length && length < 0x00800000U)) return 0;
    float x, s;
    memcpy(&x, &length, 4);
    memcpy(&s, &step, 4);
    float ratio = _mm_cvtss_f32(_mm_div_ss(_mm_set_ss(x), _mm_set_ss(s)));
    if (ratio > 65536.f) return 0;
    *count = (size_t)ratio; // positive floorf
    return 1;
}

static size_t ac_rows(const uint8_t *blend, size_t n, const uint8_t *properties) {
    size_t a, b;
    if (n <= 1 || n > 65536 ||
        fa_read_u64(blend + 0x10) >= fa_read_u64(blend + 0x18) ||
        fa_read_u64(blend + 0x50) >= fa_read_u64(blend + 0x58) ||
        !ac_segments(fa_read_u32(blend), fa_read_u32(blend + 8), &a) ||
        !ac_segments(fa_read_u32(blend + 4), fa_read_u32(blend + 0x48), &b)) return n;
    size_t k = a < b ? a : b;
    if (!k) k = 1;
    if (k >= n || (k > 1 && !fa_read_u32(properties + 8))) return n;
    if (cfg_stats >= 2) fa_atomic_fetch_add_u64(&ac_rows_saved, n - k);
    return k;
}

static void install_ac_blend(void) {
    if (!fa_2128 || !cfg_ac_blend || ac_blend_active) return;
    static const uint8_t args[] = {
        0x48,0x89,0xe9, // rcx = rbp (blend)
        0x4c,0x89,0xf2, // rdx = r14 (row count)
        0x4c,0x8b,0x84,0x24,0xe8,0,0,0 // r8 = ArmProperties*
    };
    static const uint8_t result[] = {0x49,0x89,0xc6}; // r14 = rax
    uintptr_t site = exe_base + 0x117d7b3;
    uint8_t *stub = fa_inside_bridge(site, 17, args, sizeof(args), (uintptr_t)ac_rows,
                                     result, sizeof(result), 0);
    if (!stub) return;
    if (fa_patch_entry_jmp(site, stub)) ac_blend_active = 1;
    else VirtualFree(stub, 0, MEM_RELEASE);
}
