// Specialize complete, fully powered mid-recipe ticks. Leave every
// completion, start, partial power and modded speed override to the game.
static int cfg_craft_step, craft_step_active;
static uint8_t (*cstep_native)(uint8_t *);
static void (*cstep_pollute)(void *, double, uint16_t);
static uintptr_t cstep_speed;
static const uint8_t *const *const *cstep_recipes;
static struct { uint64_t fast, fallback, checks, mism; } cstep_stats;

typedef struct {
    double left, progress, bonus, speed, pollution;
} CraftStep;

// The game rounds each product before it adds or subtracts it
#ifdef __clang__
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif

static int cstep_predict(const uint8_t *m, const uint8_t *rec, CraftStep *out) {
    double progress = *(const double *)(m + 0x248);
    double required = *(const double *)(rec + 0x278);
    double bonus = *(const double *)(m + 0x1f8);
    if (!(progress > 0 && progress < required && bonus + 1e-6 < required)) return 0;
    const uint8_t *es = *(const uint8_t *const *)(m + 0x1f0);
    if (es[0x10] != 1 || es[0x11] == 2) return 0;
    const uint8_t *proto = *(const uint8_t *const *)(m + 0x48);
    unsigned q = m[0x91];
    double base = *(const double *)(proto + 0x718);
    if (proto[0x710]) base *= (*(const double *const *)(proto + 0x1458))[q];
    double speed = *(const double *)(proto + 0x720) *
                   (*(const double *const *)(proto + 0x1418))[q];
    __m128i effects = _mm_loadl_epi64((const __m128i *)(m + 0x218));
    __m128d factors = _mm_add_pd(_mm_div_pd(_mm_cvtepi32_pd(effects), _mm_set1_pd(10000.0)),
                                 _mm_set1_pd(1.0));
    __m128d pair = _mm_mul_pd(factors, _mm_set_pd(speed, base));
    double cost = _mm_cvtsd_f64(pair);
    out->speed = _mm_cvtsd_f64(_mm_unpackhi_pd(pair, pair));
    out->left = *(const double *)(es + 0x20) - cost;
    if (!(cost > 0 && out->left >= 0 && out->left <= DBL_MAX && out->speed > 0)) return 0;

    int64_t points = (int64_t)*(const int32_t *)(m + 0x220) + *(const int32_t *)(m + 0x294);
    int32_t cap = *(const int32_t *)(rec + 0x288);
    if (points < 0) points = 0;
    if (points > cap) points = cap;
    pair = _mm_div_pd(_mm_set_pd(out->speed, (double)points), _mm_set_pd(60.0, 10000.0));
    double step = _mm_cvtsd_f64(_mm_unpackhi_pd(pair, pair));
    if (!(required - progress > step)) return 0;
    out->progress = progress + step;
    out->bonus = bonus + step * _mm_cvtsd_f64(pair);
    out->pollution = 0;
    const uint8_t *chunk = *(const uint8_t *const *)(m + 0xc8);
    const uint8_t *surface = *(const uint8_t *const *)(chunk + 0x1448);
    double emissions = *(const float *)(es + 0x14);
    if (fa_read_u16(surface + 0x81c) && emissions != 0) {
        double scale = ((double)*(const int32_t *)(m + 0x224) / 10000.0 + 1.0) *
                       *(const double *)(rec + 0x280);
        out->pollution = scale * (cost * emissions);
        if (out->pollution == 0) return 0;
    }
    return 1;
}

#ifdef __clang__
#pragma clang fp contract(on)
#elif defined(_MSC_VER)
#pragma float_control(pop)
#else
#pragma GCC pop_options
#endif

static uint8_t cstep_run(uint8_t *m) {
    const uintptr_t *vt = *(const uintptr_t **)m;
    unsigned id = fa_read_u16(m + 0x28c);
    CraftStep step;
    if (!id || vt[0x1288 / 8] != cstep_speed || !cstep_predict(m, (*cstep_recipes)[id], &step)) {
        cstep_stats.fallback++;
        return cstep_native(m);
    }
    uint8_t *es = *(uint8_t **)(m + 0x1f0);
    cstep_stats.fast++;
    if (cfg_craft_step == 2) {
        uint8_t result = cstep_native(m);
        cstep_stats.checks++;
        if (result != 1 || memcmp(es + 0x20, &step.left, 8) ||
            memcmp(m + 0x248, &step.progress, 8) || memcmp(m + 0x1f8, &step.bonus, 8))
            cstep_stats.mism++;
        return result;
    }
    *(double *)(es + 0x20) = step.left;
    if (step.pollution != 0)
        cstep_pollute(*(void **)(m + 0xc8), step.pollution,
                      fa_read_u16(*(const uint8_t **)(m + 0x48) + 0x1c8));
    ((void (*)(void *, double))vt[0x12e8 / 8])(m, step.speed);
    *(double *)(m + 0x248) = step.progress;
    *(double *)(m + 0x1f8) = step.bonus;
    return 1;
}

static int cstep_install(void) {
    int steam = fa_2128 == FA_2128_STEAM;
    uintptr_t fn = exe_base + (steam ? 0x3fe980 : 0x403470);
    cstep_speed = exe_base + (steam ? 0x3fbca0 : 0x400790);
    cstep_recipes = (const uint8_t *const *const *)(exe_base + (steam ? 0x2a43408 : 0x2a4b348));
    cstep_pollute = (void (*)(void *, double, uint16_t))(exe_base + (steam ? 0x1026030 : 0x10271d0));
    cstep_native = (uint8_t (*)(uint8_t *))fa_build_trampoline(fn, 0x4b9);
    if (!cstep_native) return 0;
    if (fa_patch_entry_jmp(fn, (void *)(uintptr_t)cstep_run)) return 1;
    VirtualFree((void *)(uintptr_t)cstep_native, 0, MEM_RELEASE);
    return 0;
}
