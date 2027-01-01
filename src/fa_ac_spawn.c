// Win64 collector set in native MSVC tree order. Copy positions and
// squared ranges once per platform, rebuilding after any collector edit.
enum { SPN_PL_SET = 0xc8, SPN_PL_SPEED = 0x2a0, SPN_MAX = 4096 };
typedef struct SpnNode {
    struct SpnNode *left, *parent, *right;
    uint8_t color, nil, padding[6];
    const uint8_t *value;
} SpnNode;

static volatile int32_t spn_dirty, spn_busy;
static void (*spn_native)(const uint8_t *, uint8_t *);
static uint64_t *(*spn_test)(const uint8_t *, uint64_t *, uint8_t *, const double *, double);

static const SpnNode *spn_increment(const SpnNode *node) {
    if (!node->right->nil) {
        node = node->right;
        while (!node->left->nil) node = node->left;
        return node;
    }
    while (!node->parent->nil && node == node->parent->right) node = node->parent;
    return node->parent;
}

typedef struct {
    const uint8_t *platform;
    const SpnNode *first;
    uint64_t epoch, size;
    double   x[SPN_MAX], y[SPN_MAX], r2[SPN_MAX];
    const uint8_t *col[SPN_MAX];
} FaSpnCopy;
typedef void (*FaSpnOffer)(const uint8_t *collector, uint8_t *chunk, uint64_t ticks);

static int cfg_ac_spawn, ac_spawn_active;
static uint64_t spn_epoch = 1;
static FaSpnCopy spn_copy;
static FaSpnOffer spn_offer;
static const double *spn_range_k;
static const uint8_t *const *const *spn_qualities;
static struct { uint64_t chunks, tests, copies, offers, checks, mism; } spn_stats;
static struct { const uint8_t *col; uint64_t ticks; } spn_expect[SPN_MAX];
static size_t spn_expect_n;

// No fused multiply-add for a product
#ifdef _MSC_VER
#pragma float_control(precise, on, push)
#define SPN_PRODUCT(v) ((void)0)
#else
#define SPN_PRODUCT(v) __asm__("" : "+x"(v))
#endif

FA_INLINE double spn_range2(const uint8_t *col) {
    const uint8_t *ranges = *(const uint8_t *const *)(*(const uint8_t *const *)(col + 0x48) + 0x520);
    const uint8_t *quality = (*spn_qualities)[col[0x91]];
    double r = (*(const double *)(ranges + 0xa8) + *(const double *)(quality + 0x400)) * *spn_range_k;
    return r * r;
}

static int spn_refresh(FaSpnCopy *c, const uint8_t *platform) {
    const SpnNode *head = *(const SpnNode *const *)(platform + SPN_PL_SET);
    uint64_t size = *(const uint64_t *)(platform + SPN_PL_SET + 8);
    if (fa_atomic_xchg_i32(&spn_dirty, 0)) ++spn_epoch;
    uint64_t epoch = spn_epoch;
    if (c->platform == platform && c->epoch == epoch && c->size == size && c->first == head->left) return 1;
    c->platform = NULL;
    if (size > SPN_MAX) return 0;
    size_t n = 0;
    for (const SpnNode *i = head->left; i != head; i = spn_increment(i), n++) {
        if (n == size) return 0;
        c->x[n] = *(const double *)(i->value + 0x198);
        c->y[n] = *(const double *)(i->value + 0x1a0);
        c->r2[n] = spn_range2(i->value);
        c->col[n] = i->value;
    }
    if (n != size) return 0;
    c->platform = platform;
    c->first = head->left;
    c->epoch = epoch;
    c->size = size;
    spn_stats.copies++;
    return 1;
}

// Ticks until the chunk enters the range, 0 if it is there already, all ones if never
static inline uint64_t spn_ticks(double t, double r2, double vv) {
    __m128d root = _mm_set_sd(r2 / vv);
    t -= _mm_cvtsd_f64(_mm_sqrt_sd(root, root));
    if (t != t) return 0U;
    if (t >= 18446744073709551616.0) return UINT64_MAX;
    return (0.0 >= t) ? 0U : (uint64_t)t;
}

static void spn_search(const uint8_t *platform, uint8_t *chunk, int dry) {
    const FaSpnCopy *c = &spn_copy;
    const double px = *(const double *)(chunk + 0x20), py = *(const double *)(chunk + 0x28);
    const double vx = *(const double *)(chunk + 0x30) + 0.0;
    const double vy = *(const double *)(platform + SPN_PL_SPEED) + *(const double *)(chunk + 0x38);
    double vxx = vx * vx, vyy = vy * vy;
    SPN_PRODUCT(vxx);
    SPN_PRODUCT(vyy);
    const double vv = vyy + vxx;
    const __m128d Px = _mm_set1_pd(px), Py = _mm_set1_pd(py), Vx = _mm_set1_pd(vx), Vy = _mm_set1_pd(vy);
    const __m128d VV = _mm_set1_pd(vv), zero = _mm_setzero_pd();
    const size_t n = c->size;
    spn_stats.chunks++;
    spn_stats.tests += n;
    for (size_t i = 0; i < n; i += 2) {
        __m128d cx = _mm_loadu_pd(&c->x[i]), cy = _mm_loadu_pd(&c->y[i]), r2 = _mm_loadu_pd(&c->r2[i]);
        __m128d dx = _mm_sub_pd(cx, Px), dy = _mm_sub_pd(cy, Py);
        __m128d a = _mm_mul_pd(Vx, dx), b = _mm_mul_pd(Vy, dy);
        SPN_PRODUCT(a);
        SPN_PRODUCT(b);
        __m128d s = _mm_add_pd(b, a); // > 0 when the chunk moves towards the collector
        __m128d e = _mm_mul_pd(dx, dx), f = _mm_mul_pd(dy, dy);
        SPN_PRODUCT(e);
        SPN_PRODUCT(f);
        __m128d away = _mm_and_pd(_mm_cmpge_pd(zero, s),
                                     _mm_cmpgt_pd(_mm_add_pd(f, e), r2));
        unsigned candidates = ~(unsigned)_mm_movemask_pd(away) & 3U;
        if (n - i < 2) candidates &= 1U;
        if (!candidates) continue;
        // Closest distance on the way
        __m128d t = _mm_div_pd(s, VV);
        __m128d qx = _mm_mul_pd(t, Vx), qy = _mm_mul_pd(t, Vy);
        SPN_PRODUCT(qx);
        SPN_PRODUCT(qy);
        qx = _mm_sub_pd(_mm_add_pd(Px, qx), cx);
        qy = _mm_sub_pd(_mm_add_pd(Py, qy), cy);
        qx = _mm_mul_pd(qx, qx);
        qy = _mm_mul_pd(qy, qy);
        SPN_PRODUCT(qx);
        SPN_PRODUCT(qy);
        candidates &= ~(unsigned)_mm_movemask_pd(_mm_cmpgt_pd(_mm_add_pd(qy, qx), r2));
        if (!candidates) continue;
        double ts[2];
        _mm_storeu_pd(ts, t);
        for (; candidates; candidates &= candidates - 1U) {
            unsigned k = (unsigned)fa_ctz64(candidates);
            uint64_t ticks = spn_ticks(ts[k], c->r2[i + k], vv);
            if (ticks == UINT64_MAX) continue;
            spn_stats.offers++;
            if (dry) {
                spn_expect[spn_expect_n].col = c->col[i + k];
                spn_expect[spn_expect_n++].ticks = ticks;
            } else {
                spn_offer(c->col[i + k], chunk, ticks);
            }
        }
    }
}

#undef SPN_PRODUCT
#ifdef _MSC_VER
#pragma float_control(pop)
#endif

static void spn_run(const uint8_t *platform, uint8_t *chunk) {
    if (!fa_atomic_cas_i32(&spn_busy, 0, 1)) {
        spn_native(platform, chunk);
        return;
    }
    if (!spn_refresh(&spn_copy, platform)) {
        spn_native(platform, chunk);
    } else if (cfg_ac_spawn == 1) {
        spn_search(platform, chunk, 0);
    } else {
        spn_expect_n = 0;
        spn_search(platform, chunk, 1);
        size_t k = 0;
        for (size_t i = 0; i < spn_copy.size; ++i) {
            const uint8_t *col = spn_copy.col[i];
            uint64_t ticks;
            spn_test(platform, &ticks, chunk, (const double *)(col + 0x198), spn_range2(col));
            if (ticks == UINT64_MAX) continue;
            if (k >= spn_expect_n || spn_expect[k].col != col || spn_expect[k].ticks != ticks)
                spn_stats.mism++;
            k++;
        }
        spn_stats.checks++;
        if (k != spn_expect_n) spn_stats.mism++;
        spn_native(platform, chunk);
    }
    fa_atomic_store_i32(&spn_busy, 0);
}

static int ac_spawn_install(void) {
    static const FaMarkSite writers[] = {
        {0x381490, 0x37c8b0, 5, 0}, // setup
        {0x384ad0, 0x37fef0, 5, 0}, // onDestroy
        {0x385550, 0x380970, 6, 0}, // setupBoundingBox
        {0x385620, 0x380a40, 12, 0}, // unsetupBoundingBox
        {0x380830, 0x37bc50, 5, 0}  // deleting destructor
    };
    int steam = fa_2128 == FA_2128_STEAM;
    uintptr_t fn = exe_base + (steam ? 0xffcc10 : 0x1002d50);
    spn_range_k = (const double *)(exe_base + (steam ? 0x2470fb0 : 0x24794a0));
    spn_qualities = (const uint8_t *const *const *)(exe_base + (steam ? 0x2a43520 : 0x2a4b460));
    spn_offer = (FaSpnOffer)(exe_base + (steam ? 0x37cfc0 : 0x381ba0));
    spn_test = (uint64_t *(*)(const uint8_t *, uint64_t *, uint8_t *, const double *, double))
        (exe_base + (steam ? 0xffcaf0 : 0x1002c30));
    spn_native = (void (*)(const uint8_t *, uint8_t *))fa_build_trampoline(fn, 0x133);
    if (!spn_native) return 0;
    if (fa_mark_sites(writers, sizeof(writers) / sizeof(writers[0]), &spn_dirty) &&
        fa_patch_entry_jmp(fn, (void *)(uintptr_t)spn_run)) return 1;
    VirtualFree((void *)(uintptr_t)spn_native, 0, MEM_RELEASE);
    return 0;
}
