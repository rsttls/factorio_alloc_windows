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
    if (FA_STATS_DETAIL) fa_atomic_fetch_add_u64(&ac_rows_saved, n - k);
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
    uintptr_t site = exe_base + (fa_2128 == FA_2128_STEAM ? 0x117b4f3U : 0x117d7b3U);
    uint8_t *stub = fa_inside_bridge(site, 17, args, sizeof(args), (uintptr_t)ac_rows,
                                     result, sizeof(result), 0);
    if (!stub) return;
    if (fa_patch_entry_jmp(site, stub)) ac_blend_active = 1;
    else VirtualFree(stub, 0, MEM_RELEASE);
}

static int cfg_ac_nurbs, ac_nurbs_active;
static uint64_t ac_samples;

typedef struct { double x, y; } AcnPoint;
typedef struct {
    int degree;
    uint32_t flags;
    uintptr_t points, points_end, points_cap;
    uintptr_t knots, knots_end;
} AcnInput;
FA_STATIC_ASSERT(offsetof(AcnInput, knots) == 0x20, nurbs_vector_offsets);


#ifdef __clang__
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

// Validate the current curve without retaining any game pointers.
static int fa_acn_prepare(const AcnInput *in) {
    if (in->degree != 2 || !in->points || !in->knots ||
        in->points % 8 || in->knots % 4 ||
        in->points_end <= in->points || in->knots_end <= in->knots ||
        _MM_GET_ROUNDING_MODE() != _MM_ROUND_NEAREST) return -1;
    size_t bytes = in->points_end - in->points, n = bytes / sizeof(AcnPoint);
    if (bytes % sizeof(AcnPoint) || n < 3 || n > 64 ||
        in->knots_end - in->knots != (n + 3) * sizeof(float)) return -1;
    const AcnPoint *p = (const AcnPoint *)in->points;
    const float *k = (const float *)in->knots;
    if (k[0] != 0 || k[1] != 0 || k[2] != 0 ||
        k[n] != 1 || k[n+1] != 1 || k[n+2] != 1) return -1;
    for (size_t i = 0; i < n; ++i) {
        if (!(fabs(p[i].x) <= 1e9 && fabs(p[i].y) <= 1e9)) return -1;
        if (i >= 2 && !(k[i+1] - k[i] >= 1e-12f)) return -1;
    }
    return (int)n;
}

// For k[j] <= t < k[j+1] only three quadratic basis functions and two
// linear ones have support. The native recurrence uses a float division
// for its leading term but a rounded reciprocal and double intermediates
// for the other terms. In particular lo and lead need not be equal.
static int fa_acn_sample(const AcnPoint *points, const float *k, int n, float t,
                         AcnPoint *pt, AcnPoint *dv) {
    if (n < 3 || !(t > 0 && t < 1)) return 0;
    int j = 2;
    while (j < n && k[j+1] <= t) ++j;
    if (j == n) return 0;
    const float l = k[j-1], a = k[j], b = k[j+1], r = k[j+2];

    const float inv = (float)(1.0 / ((double)b - a));
    const float hi = (float)(((double)b - t) * inv);
    const float lo = (float)(((double)t - a) * inv);
    const float lead = (t - a) / (b - a);
    const float u = (float)(((double)b - t) * (float)(hi / ((double)b - l)));
    const float mid = (double)hi < 1e-6 ? 0.0f : (hi * (t - l)) / (b - l);
    const float v = (float)((double)mid + ((double)r - t) * (float)(lo / ((double)r - a)));
    const float w = (double)lead < 1e-6 ? 0.0f : (lead * (t - a)) / (r - a);
    const float left = 2.0f / (b - l), right = 2.0f / (r - a);

    const AcnPoint p = points[j-2], q = points[j-1], z = points[j];
    pt->x = 0.0 + p.x * u + q.x * v + z.x * w;
    pt->y = 0.0 + p.y * u + q.y * v + z.y * w;
    dv->x = 0.0 + (q.x - p.x) * left * hi + (z.x - q.x) * right * lead;
    dv->y = 0.0 + (q.y - p.y) * left * hi + (z.y - q.y) * right * lead;
    return 1;
}

#ifdef __clang__
#pragma clang fp contract(on)
#elif defined(_MSC_VER)
#pragma float_control(pop)
#else
#pragma GCC pop_options
#endif

static int ac_interpolate(const void *curve, float t, AcnPoint out[2]) {
    AcnInput in;
    memcpy(&in, curve, sizeof(in));
    int n = fa_acn_prepare(&in);
    if (!fa_acn_sample((const AcnPoint *)in.points, (const float *)in.knots,
                       n, t, out, out + 1)) return 0;
    if (FA_STATS_DETAIL) fa_atomic_fetch_add_u64(&ac_samples, 1);
    return 1;
}

// AngularUniformSegmentedLine::fromNURBS. Only the interior samples. The
// native loop owns the adaptive step, previous point and all allocations.
static void install_ac_nurbs(void) {
    if (!fa_2128 || !cfg_ac_nurbs || ac_nurbs_active) return;
    static const uint8_t args[] = {
        0x4c,0x89,0xf1,                 // rcx = r14 (curve)
        0x41,0x0f,0x28,0xc8,            // xmm1 = xmm8 (t)
        0x4c,0x8d,0x44,0x24,0x20        // r8 = &point
    };
    static const uint8_t result[] = {
        0xf2,0x0f,0x10,0x74,0x24,0x20, // xmm6 = point.x
        0xf2,0x0f,0x10,0x7c,0x24,0x28, // xmm7 = point.y
        0x48,0x8d,0x44,0x24,0x30       // rax = &derivative
    };
    uintptr_t site = exe_base + (fa_2128 == FA_2128_STEAM ? 0x117b1d4U : 0x117d494U);
    uintptr_t skip = exe_base + (fa_2128 == FA_2128_STEAM ? 0x117b257U : 0x117d517U);
    uint8_t *stub = fa_inside_bridge(site, 17, args, sizeof(args), (uintptr_t)ac_interpolate,
                                     result, sizeof(result), skip);
    if (!stub) return;
    if (fa_patch_entry_jmp(site, stub)) ac_nurbs_active = 1;
    else VirtualFree(stub, 0, MEM_RELEASE);
}
