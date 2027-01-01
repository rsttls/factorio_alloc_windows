// ============================================================================
// Radar::scanSector Sector Search Geometry Reuse (FA_RADAR_SCAN)
// Windows x64 port:
//   Modes:
//     0 = off
//     1 = ordered axes (ring-order walk over stack-built col slices + BMI2 axes)
//     2 = shadow diagnostic + live bitwise verifier (FA_STATS=2)
//     3 = ordered axes + prefetchnta lookahead (PF_DIST = 12)
//     4 = columns-first (default: contiguous SubChart** scan, radar_rank tie-break)
//     5 = columns-first + prefetchnta lookahead (PF_DIST = 8)
// ============================================================================

#define FA_RSCAN_M          19
#define FA_RSCAN_D          39
#define FA_RSCAN_MAX        (FA_RSCAN_D * FA_RSCAN_D)
#define FA_RSCAN_ORD_PF     12
#define FA_RSCAN_COL_PF     8

typedef struct {
    uint64_t pos;   // (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32)
    uint64_t kind;  // 0 = selected, 1 = missing, 2 = fallback to native
} FaRadarScanResult;

typedef struct {
    const uint64_t *const *entries;
    int32_t y_lo;
    int32_t y_hi;
} FaChartCol;

typedef struct {
    uint64_t total;
    uint64_t eligible;
    uint64_t holes;
    uint64_t ord_mismatch;
    uint64_t col_mismatch;
    uint64_t other_tid;
    uint64_t unpaired;
    uint64_t ord_cyc;
    uint64_t col_cyc;
} FaRscanStats;

typedef struct {
    uint64_t          active;
    FaRadarScanResult ord_res;
    FaRadarScanResult col_res;
} FaRscanShadowTls;

static FA_ALIGNED(64) uint16_t rscan_path_u16[FA_RSCAN_MAX];
static FA_ALIGNED(64) uint16_t rscan_rank[FA_RSCAN_D][FA_RSCAN_D];
static int rscan_tables_ready;
static FaRscanStats rscan_stats;
static volatile LONG rscan_diag_tid;

static FA_TLS FaRscanShadowTls tls_rscan_shadow;
#ifdef FA_TLS_GET
  #define tls_rscan_shadow FA_TLS_GET(tls_rscan_shadow)
#endif

static void fa_rscan_init_tables(void) {
    if (rscan_tables_ready) return;
    int n = 0;
    for (int r = 0; r <= FA_RSCAN_M; r++) {
        int x = FA_RSCAN_M - r;
        int y = FA_RSCAN_M - r;
        int steps = r ? (8 * r) : 1;
        for (int k = 0; k < steps; k++) {
            rscan_rank[x][y] = (uint16_t)n;
            rscan_path_u16[n++] = (uint16_t)(((uint32_t)y << 8) | (uint32_t)x);
            if (k < 2 * r) x++;
            else if (k < 4 * r) y++;
            else if (k < 6 * r) x--;
            else y--;
        }
    }
    rscan_tables_ready = 1;
}

static inline uint32_t fa_rscan_zigzag(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (u << 1) ^ (0u - (u >> 31));
}

static inline uint64_t fa_rscan_pack_pos(int32_t x, int32_t y) {
    return (uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32);
}

static inline uint32_t fa_rscan_read_u32_at(const uint8_t *p, uint32_t off) {
    uint32_t v = 0;
    memcpy(&v, p + off, 4);
    return v;
}

static inline int32_t fa_rscan_read_i32_at(const uint8_t *p, uint32_t off) {
    int32_t v = 0;
    memcpy(&v, p + off, 4);
    return v;
}

static inline const uint8_t *fa_rscan_read_ptr_at(const uint8_t *p, uint32_t off) {
    const uint8_t *v = NULL;
    memcpy(&v, p + off, 8);
    return v;
}

static inline int fa_rscan_prepare(const uint8_t *chart, const uint8_t *radar,
                                   uint64_t packed_center, int32_t r,
                                   uintptr_t grid_addr[FA_RSCAN_D],
                                   const uint64_t **out_bits, uint64_t *out_words,
                                   int *out_l, int *out_h,
                                   int32_t *out_cx, int32_t *out_cy) {
    if (r < 1 || r > FA_RSCAN_M) return 0;
    int32_t cx = (int32_t)(uint32_t)(packed_center & 0xffffffffULL);
    int32_t cy = (int32_t)(uint32_t)(packed_center >> 32);

    const uint8_t *surf = fa_rscan_read_ptr_at(radar, fa_radar_scan.ent_surf_off);
    const uint8_t *mgs  = fa_rscan_read_ptr_at(surf, fa_radar_scan.surf_mgs_off);
    uint32_t map_w = fa_rscan_read_u32_at(mgs, fa_radar_scan.mgs_w_off);
    uint32_t map_h = fa_rscan_read_u32_at(mgs, fa_radar_scan.mgs_h_off);

    int64_t min_tx = -(int64_t)(map_w >> 1);
    int64_t max_tx = (int64_t)(((uint64_t)map_w + 1ULL) >> 1);
    int64_t min_ty = -(int64_t)(map_h >> 1);
    int64_t max_ty = (int64_t)(((uint64_t)map_h + 1ULL) >> 1);

    int64_t x0 = (int64_t)cx - (int64_t)r;
    int64_t x1 = (int64_t)cx + (int64_t)r;
    int64_t y0 = (int64_t)cy - (int64_t)r;
    int64_t y1 = (int64_t)cy + (int64_t)r;

    if (x0 < -67108864LL || x1 > 67108863LL || y0 < -67108864LL || y1 > 67108863LL ||
        (x0 * 32) < min_tx || ((x1 * 32) + 31LL) >= max_tx ||
        (y0 * 32) < min_ty || ((y1 * 32) + 31LL) >= max_ty) {
        return 0;
    }

    const FaChartCol *cols = (const FaChartCol *)fa_rscan_read_ptr_at(chart, fa_radar_scan.chart_cols_off);
    int32_t x_lo = fa_rscan_read_i32_at(chart, fa_radar_scan.chart_xlo_off);
    int32_t x_hi = fa_rscan_read_i32_at(chart, fa_radar_scan.chart_xhi_off);
    if (!cols || x0 < (int64_t)x_lo || x1 >= (int64_t)x_hi) return 0;

    int l = FA_RSCAN_M - r;
    int h = FA_RSCAN_M + r;
    for (int i = l; i <= h; i++) {
        int64_t ix = (int64_t)cx + (int64_t)(i - FA_RSCAN_M) - (int64_t)x_lo;
        FaChartCol c = cols[ix];
        if (!c.entries || y0 < (int64_t)c.y_lo || y1 >= (int64_t)c.y_hi) return 0;
        const uint64_t *const *y0_ptr = c.entries + (y0 - (int64_t)c.y_lo);
        grid_addr[i] = (uintptr_t)y0_ptr - (uintptr_t)l * sizeof(const uint64_t *);
    }

    const uint64_t *req_b = (const uint64_t *)fa_rscan_read_ptr_at(chart, fa_radar_scan.chart_req_beg_off);
    const uint64_t *req_e = (const uint64_t *)fa_rscan_read_ptr_at(chart, fa_radar_scan.chart_req_end_off);
    // Never turn a reversed or partial range into a huge unsigned word count.
    uintptr_t bytes = (uintptr_t)req_e - (uintptr_t)req_b;
    if ((uintptr_t)req_e < (uintptr_t)req_b || (bytes && !req_b) ||
        ((uintptr_t)req_b | bytes) % sizeof(uint64_t)) return 0;
    uint64_t words = bytes / sizeof(uint64_t);

    *out_bits  = req_b;
    *out_words = words;
    *out_l     = l;
    *out_h     = h;
    *out_cx    = cx;
    *out_cy    = cy;
    return 1;
}

FA_BMI2_INLINE
void fa_rscan_fill_axes(int32_t cx, int32_t cy, int l, int h,
                        uint64_t ax[FA_RSCAN_D], uint64_t ay[FA_RSCAN_D]) {
    for (int i = l; i <= h; i++) {
        ax[i] = _pdep_u64((uint64_t)fa_rscan_zigzag(cx + (i - FA_RSCAN_M)), 0x5555555555555555ULL);
        ay[i] = _pdep_u64((uint64_t)fa_rscan_zigzag(cy + (i - FA_RSCAN_M)), 0xaaaaaaaaaaaaaaaaULL);
    }
}

static inline FaRadarScanResult fa_rscan_ordered_core(const uintptr_t grid_addr[FA_RSCAN_D],
                                                      const uint64_t ax[FA_RSCAN_D],
                                                      const uint64_t ay[FA_RSCAN_D],
                                                      const uint64_t *bits, uint64_t words,
                                                      int32_t cx, int32_t cy, int32_t r,
                                                      int use_pf) {
    int n = (2 * r + 1) * (2 * r + 1);
    uint64_t best = UINT64_MAX;
    int best_i = FA_RSCAN_M, best_j = FA_RSCAN_M;
    FaRadarScanResult res;

    if (use_pf && n > FA_RSCAN_ORD_PF) {
        int lim = n - FA_RSCAN_ORD_PF;
        for (int k = 0; k < lim; k++) {
            uint16_t pstep = rscan_path_u16[k + FA_RSCAN_ORD_PF];
            const uint64_t *const *pcol = (const uint64_t *const *)grid_addr[pstep & 0xffU];
            const uint64_t *psc = pcol[pstep >> 8];
            if (psc) _mm_prefetch((const char *)psc, _MM_HINT_NTA);

            uint16_t step = rscan_path_u16[k];
            int i = step & 0xffU;
            int j = step >> 8;
            uint64_t z = ax[i] | ay[j];
            if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
            const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
            const uint64_t *sc = col[j];
            if (!sc) {
                res.pos  = fa_rscan_pack_pos(cx + (i - FA_RSCAN_M), cy + (j - FA_RSCAN_M));
                res.kind = 1ULL;
                return res;
            }
            uint64_t t = *sc;
            if (t < best) { best = t; best_i = i; best_j = j; }
        }
        for (int k = lim; k < n; k++) {
            uint16_t step = rscan_path_u16[k];
            int i = step & 0xffU;
            int j = step >> 8;
            uint64_t z = ax[i] | ay[j];
            if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
            const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
            const uint64_t *sc = col[j];
            if (!sc) {
                res.pos  = fa_rscan_pack_pos(cx + (i - FA_RSCAN_M), cy + (j - FA_RSCAN_M));
                res.kind = 1ULL;
                return res;
            }
            uint64_t t = *sc;
            if (t < best) { best = t; best_i = i; best_j = j; }
        }
    } else {
        for (int k = 0; k < n; k++) {
            uint16_t step = rscan_path_u16[k];
            int i = step & 0xffU;
            int j = step >> 8;
            uint64_t z = ax[i] | ay[j];
            if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
            const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
            const uint64_t *sc = col[j];
            if (!sc) {
                res.pos  = fa_rscan_pack_pos(cx + (i - FA_RSCAN_M), cy + (j - FA_RSCAN_M));
                res.kind = 1ULL;
                return res;
            }
            uint64_t t = *sc;
            if (t < best) { best = t; best_i = i; best_j = j; }
        }
    }
    res.pos  = fa_rscan_pack_pos(cx + (best_i - FA_RSCAN_M), cy + (best_j - FA_RSCAN_M));
    res.kind = 0ULL;
    return res;
}

static inline FaRadarScanResult fa_rscan_columns_core(const uintptr_t grid_addr[FA_RSCAN_D],
                                                      const uint64_t ax[FA_RSCAN_D],
                                                      const uint64_t ay[FA_RSCAN_D],
                                                      const uint64_t *bits, uint64_t words,
                                                      int l, int h,
                                                      int32_t cx, int32_t cy, int32_t r,
                                                      int use_pf) {
    uint64_t best = UINT64_MAX;
    int best_i = FA_RSCAN_M, best_j = FA_RSCAN_M;
    uint16_t best_rank = 0;
    FaRadarScanResult res;

    for (int i = l; i <= h; i++) {
        const uint64_t *const *col = (const uint64_t *const *)grid_addr[i];
        uint64_t u = ax[i];
        if (use_pf && (h - l + 1) > FA_RSCAN_COL_PF) {
            int jlim = h - FA_RSCAN_COL_PF + 1;
            for (int j = l; j < jlim; j++) {
                const uint64_t *psc = col[j + FA_RSCAN_COL_PF];
                if (psc) _mm_prefetch((const char *)psc, _MM_HINT_NTA);
                uint64_t z = u | ay[j];
                if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
                const uint64_t *sc = col[j];
                if (!sc) return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
                uint64_t t = *sc;
                if (t <= best) {
                    uint16_t rk = rscan_rank[i][j];
                    if (t < best || rk < best_rank) {
                        best = t; best_i = i; best_j = j; best_rank = rk;
                    }
                }
            }
            for (int j = jlim; j <= h; j++) {
                uint64_t z = u | ay[j];
                if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
                const uint64_t *sc = col[j];
                if (!sc) return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
                uint64_t t = *sc;
                if (t <= best) {
                    uint16_t rk = rscan_rank[i][j];
                    if (t < best || rk < best_rank) {
                        best = t; best_i = i; best_j = j; best_rank = rk;
                    }
                }
            }
        } else {
            for (int j = l; j <= h; j++) {
                uint64_t z = u | ay[j];
                if ((z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL)) continue;
                const uint64_t *sc = col[j];
                if (!sc) return fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
                uint64_t t = *sc;
                if (t <= best) {
                    uint16_t rk = rscan_rank[i][j];
                    if (t < best || rk < best_rank) {
                        best = t; best_i = i; best_j = j; best_rank = rk;
                    }
                }
            }
        }
    }
    res.pos  = fa_rscan_pack_pos(cx + (best_i - FA_RSCAN_M), cy + (best_j - FA_RSCAN_M));
    res.kind = 0ULL;
    return res;
}

FA_BMI2_FN
static void __cdecl fa_rscan_ordered_live(const uint8_t *chart, const uint8_t *radar,
                                          uint64_t packed_center, int32_t r,
                                          FaRadarScanResult *out) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, &bits, &words, &l, &h, &cx, &cy)) {
        out->pos = 0ULL; out->kind = 2ULL; return;
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    *out = fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
}

FA_BMI2_FN
static void __cdecl fa_rscan_ordered_pf_live(const uint8_t *chart, const uint8_t *radar,
                                             uint64_t packed_center, int32_t r,
                                             FaRadarScanResult *out) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, &bits, &words, &l, &h, &cx, &cy)) {
        out->pos = 0ULL; out->kind = 2ULL; return;
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    *out = fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 1);
}

#include "fa_radar_queue.c"

FA_BMI2_FN
static void __cdecl fa_rscan_columns_live(const uint8_t *chart, const uint8_t *radar,
                                          uint64_t packed_center, int32_t r,
                                          FaRadarScanResult *out) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, &bits, &words, &l, &h, &cx, &cy)) {
        out->pos = 0ULL; out->kind = 2ULL; return;
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    if (rq_cache && fa_atomic_cas_i32(&rq_busy, 0, 1)) {
        uint64_t pos = 0;
        int ok = !rq_disabled && rq_select(chart, radar, packed_center, r, grid_addr,
                                           ax, ay, bits, words, cx, cy, &pos);
        if (ok && cfg_radar_queue == 1) {
            out->pos = pos;
            out->kind = 0;
        } else {
            *out = fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 0);
            if (ok) {
                rq_stats.checks++;
                if (out->kind || out->pos != pos) {
                    rq_stats.mismatches++;
                    rq_disabled = 1;
                }
            }
        }
        fa_atomic_store_i32(&rq_busy, 0);
        return;
    }
    *out = fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 0);
}

FA_BMI2_FN
static void __cdecl fa_rscan_columns_pf_live(const uint8_t *chart, const uint8_t *radar,
                                             uint64_t packed_center, int32_t r,
                                             FaRadarScanResult *out) {
    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, &bits, &words, &l, &h, &cx, &cy)) {
        out->pos = 0ULL; out->kind = 2ULL; return;
    }
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    *out = fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 1);
}

FA_BMI2_FN
static void __cdecl fa_rscan_shadow_enter(const uint8_t *chart, const uint8_t *radar,
                                          uint64_t packed_center, int32_t r) {
    uint32_t tid = GetCurrentThreadId();
    LONG owner = InterlockedCompareExchange(&rscan_diag_tid, (LONG)tid, 0);
    if (owner && tid != (uint32_t)owner) {
        fa_simd_atomic_fetch_add_u64_relaxed(&rscan_stats.other_tid, 1ULL);
        tls_rscan_shadow.active = 0;
        return;
    }
    if (tls_rscan_shadow.active) rscan_stats.unpaired++;
    rscan_stats.total++;

    uintptr_t grid_addr[FA_RSCAN_D];
    uint64_t ax[FA_RSCAN_D], ay[FA_RSCAN_D];
    const uint64_t *bits = NULL;
    uint64_t words = 0;
    int l = 0, h = 0;
    int32_t cx = 0, cy = 0;
    if (!fa_rscan_prepare(chart, radar, packed_center, r, grid_addr, &bits, &words, &l, &h, &cx, &cy)) {
        tls_rscan_shadow.active = 0;
        return;
    }
    rscan_stats.eligible++;
    uint64_t t0 = fa_rdtsc();
    fa_rscan_fill_axes(cx, cy, l, h, ax, ay);
    FaRadarScanResult o_res = fa_rscan_ordered_core(grid_addr, ax, ay, bits, words, cx, cy, r, 0);
    uint64_t t1 = fa_rdtsc();
    FaRadarScanResult c_res = fa_rscan_columns_core(grid_addr, ax, ay, bits, words, l, h, cx, cy, r, 0);
    uint64_t t2 = fa_rdtsc();
    rscan_stats.ord_cyc += (t1 - t0);
    rscan_stats.col_cyc += (t2 - t1);
    if (o_res.kind == 1ULL) rscan_stats.holes++;

    tls_rscan_shadow.active  = 1ULL;
    tls_rscan_shadow.ord_res = o_res;
    tls_rscan_shadow.col_res = c_res;
}

static void __cdecl fa_rscan_shadow_verify(uint64_t kind, uint64_t pos) {
    if (!tls_rscan_shadow.active) return;
    tls_rscan_shadow.active = 0ULL;
    if (tls_rscan_shadow.ord_res.kind != kind || tls_rscan_shadow.ord_res.pos != pos) {
        rscan_stats.ord_mismatch++;
    }
    if (tls_rscan_shadow.col_res.kind != kind || tls_rscan_shadow.col_res.pos != pos) {
        rscan_stats.col_mismatch++;
    }
}

static void fa_radar_scan_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!radar_scan_active) { buf[0] = '\0'; return; }
    double ao = rscan_stats.eligible ? (double)rscan_stats.ord_cyc / (double)rscan_stats.eligible : 0.0;
    double ac = rscan_stats.eligible ? (double)rscan_stats.col_cyc / (double)rscan_stats.eligible : 0.0;
    snprintf(buf, cap,
             "[FA-WIN] rscan: tot=%" PRIu64 " elig=%" PRIu64 " holes=%" PRIu64
             " mism=(ord=%" PRIu64 ",col=%" PRIu64 ") cyc=(ord=%.0f,col=%.0f)\n",
             rscan_stats.total, rscan_stats.eligible, rscan_stats.holes,
             rscan_stats.ord_mismatch, rscan_stats.col_mismatch, ao, ac);
}

static void rs_emit(uint8_t *buf, size_t *pos, const void *src, size_t n) {
    memcpy(buf + *pos, src, n);
    *pos += n;
}

static void rs_emit_jmp_abs(uint8_t *buf, size_t *pos, uintptr_t target) {
    uint8_t p[14] = { 0xff, 0x25, 0, 0, 0, 0 };
    uint64_t t = (uint64_t)target;
    memcpy(p + 6, &t, 8);
    rs_emit(buf, pos, p, 14);
}

static void rs_emit_call_abs(uint8_t *buf, size_t *pos, uintptr_t fn) {
    uint8_t m[12] = { 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0 };
    uint64_t f = (uint64_t)fn;
    memcpy(m + 2, &f, 8);
    rs_emit(buf, pos, m, 12);
}

static int fa_rscan_install_mode(const FaRadarScanInfo *info, int mode) {
    fa_rscan_init_tables();
    if (mode == 2 && !info->diag_valid) return 0;

    uint8_t *page = fa_alloc_exec_page(info->hook_addr, 4096U);
    if (!page) return 0;
    size_t pos = 0;

    uintptr_t fn = (mode == 1) ? (uintptr_t)fa_rscan_ordered_live
                 : (mode == 2) ? (uintptr_t)fa_rscan_shadow_enter
                 : (mode == 3) ? (uintptr_t)fa_rscan_ordered_pf_live
                 : (mode == 4) ? (uintptr_t)fa_rscan_columns_live
                               : (uintptr_t)fa_rscan_columns_pf_live;

    // Hook stub (all callee-saved regs preserved by Win64 C ABI):
    // sub rsp, 0x40 (keeps 16-byte alignment; stack slots shift by +0x40)
    // mov rcx, [rsp + 0x40 + chart_slot]
    // mov rdx, [rsp + 0x40 + radar_slot]
    // mov r8,  [rsp + 0x40 + sel_slot]
    // mov r9d, [rsp + 0x40 + radius_slot]
    // [live mode] lea rax, [rsp + 0x30]; mov [rsp + 0x20], rax
    // call fn
    uint8_t sub_rsp[4] = { 0x48, 0x83, 0xec, 0x40 };
    rs_emit(page, &pos, sub_rsp, 4);

    uint32_t d_chart  = 0x40U + info->chart_slot;
    uint32_t d_radar  = 0x40U + info->radar_slot;
    uint32_t d_sel    = 0x40U + info->sel_slot;
    uint32_t d_radius = 0x40U + info->radius_slot;

    uint8_t ld_rcx[4] = { 0x48, 0x8b, 0x8c, 0x24 }; rs_emit(page, &pos, ld_rcx, 4); rs_emit(page, &pos, &d_chart, 4);
    uint8_t ld_rdx[4] = { 0x48, 0x8b, 0x94, 0x24 }; rs_emit(page, &pos, ld_rdx, 4); rs_emit(page, &pos, &d_radar, 4);
    uint8_t ld_r8[4]  = { 0x4c, 0x8b, 0x84, 0x24 }; rs_emit(page, &pos, ld_r8,  4); rs_emit(page, &pos, &d_sel,   4);
    uint8_t ld_r9[4]  = { 0x44, 0x8b, 0x8c, 0x24 }; rs_emit(page, &pos, ld_r9,  4); rs_emit(page, &pos, &d_radius,4);

    if (mode == 2) {
        rs_emit_call_abs(page, &pos, fn);
        uint8_t add_rsp[4] = { 0x48, 0x83, 0xc4, 0x40 };
        rs_emit(page, &pos, add_rsp, 4);
        // Restore r9 = [rsp + chart_slot], r10d = 1
        uint8_t rr9[4] = { 0x4c, 0x8b, 0x8c, 0x24 }; rs_emit(page, &pos, rr9, 4); rs_emit(page, &pos, &info->chart_slot, 4);
        uint8_t rr10[6] = { 0x41, 0xba, 0x01, 0x00, 0x00, 0x00 }; rs_emit(page, &pos, rr10, 6);
        rs_emit(page, &pos, info->hook_orig, info->hook_len);
        rs_emit_jmp_abs(page, &pos, info->resume_addr);
    } else {
        // lea rax, [rsp + 0x30]; mov [rsp + 0x20], rax
        uint8_t arg5[10] = {
            0x48, 0x8d, 0x44, 0x24, 0x30,
            0x48, 0x89, 0x44, 0x24, 0x20
        };
        rs_emit(page, &pos, arg5, 10);
        rs_emit_call_abs(page, &pos, fn);
        // Load pos -> rax, kind -> rdx
        uint8_t ld_res[10] = {
            0x48, 0x8b, 0x44, 0x24, 0x30,
            0x48, 0x8b, 0x54, 0x24, 0x38
        };
        rs_emit(page, &pos, ld_res, 10);
        uint8_t add_rsp[4] = { 0x48, 0x83, 0xc4, 0x40 };
        rs_emit(page, &pos, add_rsp, 4);
        // Restore r9 = [rsp + chart_slot], r10d = 1
        uint8_t rr9[4] = { 0x4c, 0x8b, 0x8c, 0x24 }; rs_emit(page, &pos, rr9, 4); rs_emit(page, &pos, &info->chart_slot, 4);
        uint8_t rr10[6] = { 0x41, 0xba, 0x01, 0x00, 0x00, 0x00 }; rs_emit(page, &pos, rr10, 6);
        // test edx, edx; je .sel; cmp edx, 1; je .miss; fallback
        uint8_t t0[4] = { 0x85, 0xd2, 0x0f, 0x84 };
        rs_emit(page, &pos, t0, 4);
        size_t j_sel = pos; uint32_t z = 0; rs_emit(page, &pos, &z, 4);
        uint8_t t1[5] = { 0x83, 0xfa, 0x01, 0x0f, 0x84 };
        rs_emit(page, &pos, t1, 5);
        size_t j_miss = pos; rs_emit(page, &pos, &z, 4);
        // Fallback
        rs_emit(page, &pos, info->hook_orig, info->hook_len);
        rs_emit_jmp_abs(page, &pos, info->resume_addr);
        // .sel: [rsp + sel_slot] = rax; r14d = (uint32_t)rax; ebp = (uint32_t)(rax >> 32); jmp selected_exit
        size_t lbl_sel = pos;
        int32_t ds = (int32_t)(lbl_sel - (j_sel + 4U));
        memcpy(page + j_sel, &ds, 4);
        uint8_t st_sel[4] = { 0x48, 0x89, 0x84, 0x24 }; rs_emit(page, &pos, st_sel, 4); rs_emit(page, &pos, &info->sel_slot, 4);
        uint8_t mv_r14[3] = { 0x41, 0x89, 0xc6 }; rs_emit(page, &pos, mv_r14, 3);
        uint8_t shr_rax[4] = { 0x48, 0xc1, 0xe8, 0x20 }; rs_emit(page, &pos, shr_rax, 4);
        uint8_t mv_ebp[2] = { 0x89, 0xc5 }; rs_emit(page, &pos, mv_ebp, 2);
        rs_emit_jmp_abs(page, &pos, info->selected_exit);
        // .miss: [rsp + miss_slot] = rax; jmp missing_exit
        size_t lbl_miss = pos;
        int32_t dm = (int32_t)(lbl_miss - (j_miss + 4U));
        memcpy(page + j_miss, &dm, 4);
        uint8_t st_miss[4] = { 0x48, 0x89, 0x84, 0x24 }; rs_emit(page, &pos, st_miss, 4); rs_emit(page, &pos, &info->miss_slot, 4);
        rs_emit_jmp_abs(page, &pos, info->missing_exit);
    }

    FaPatch patches[3];
    patches[0] = fa_jump_patch(info->hook_addr, (uintptr_t)page);
    if (mode == 2) {
        uint8_t *sel_stub = page + 512;
        uint8_t *miss_stub = page + 768;
        size_t sp = 0;
        uint8_t sv_in[4] = { 0x48, 0x83, 0xec, 0x30 };
        rs_emit(sel_stub, &sp, sv_in, 4);
        rs_emit(sel_stub, &sp, "\x4c\x89\x4c\x24\x20", 5); // save r9
        rs_emit(sel_stub, &sp, "\x4c\x89\x54\x24\x28", 5); // save r10
        rs_emit(sel_stub, &sp, "\x31\xc9", 2); // xor ecx, ecx (kind=0)
        uint32_t d_s = 0x30U + info->sel_slot;
        rs_emit(sel_stub, &sp, "\x48\x8b\x94\x24", 4); rs_emit(sel_stub, &sp, &d_s, 4);
        rs_emit_call_abs(sel_stub, &sp, (uintptr_t)fa_rscan_shadow_verify);
        rs_emit(sel_stub, &sp, "\x4c\x8b\x4c\x24\x20", 5); // restore r9
        rs_emit(sel_stub, &sp, "\x4c\x8b\x54\x24\x28", 5); // restore r10
        rs_emit(sel_stub, &sp, "\x48\x83\xc4\x30", 4);
        rs_emit(sel_stub, &sp, info->sel_orig, info->sel_len);
        rs_emit_jmp_abs(sel_stub, &sp, info->sel_resume);


        size_t mp = 0;
        rs_emit(miss_stub, &mp, sv_in, 4);
        rs_emit(miss_stub, &mp, "\x4c\x89\x4c\x24\x20", 5); // save r9
        rs_emit(miss_stub, &mp, "\x4c\x89\x54\x24\x28", 5); // save r10
        rs_emit(miss_stub, &mp, "\xb9\x01\x00\x00\x00", 5); // mov ecx, 1 (kind=1)
        uint32_t d_m = 0x30U + info->miss_slot;
        rs_emit(miss_stub, &mp, "\x48\x8b\x94\x24", 4); rs_emit(miss_stub, &mp, &d_m, 4);
        rs_emit_call_abs(miss_stub, &mp, (uintptr_t)fa_rscan_shadow_verify);
        rs_emit(miss_stub, &mp, "\x4c\x8b\x4c\x24\x20", 5); // restore r9
        rs_emit(miss_stub, &mp, "\x4c\x8b\x54\x24\x28", 5); // restore r10
        rs_emit(miss_stub, &mp, "\x48\x83\xc4\x30", 4);
        // Replay missing_exit with relocated call to req_chunk_addr
        rs_emit(miss_stub, &mp, info->miss_orig, 11);
        rs_emit_call_abs(miss_stub, &mp, info->req_chunk_addr);
        rs_emit_jmp_abs(miss_stub, &mp, info->miss_resume);
        patches[1] = fa_jump_patch(info->selected_exit, (uintptr_t)sel_stub);
        patches[2] = fa_jump_patch(info->missing_exit, (uintptr_t)miss_stub);
    }
    if (!fa_seal_code(page, 4096) || !fa_apply_patches(patches, mode == 2 ? 3 : 1)) {
        VirtualFree(page, 0, MEM_RELEASE);
        return 0;
    }
    return 1;
}

static void install_radar_scan_detour(void) {
    if (cfg_radar_scan < 1 || cfg_radar_scan > 5 || radar_scan_active) return;
    if (!fa_has_bmi2()) {
        static const char msg[] = "[FA-WIN] warn: FA_RADAR_SCAN requires BMI2 CPU support\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }
    if (!exe_func_count || !discover_radar_scan(&fa_radar_scan) || !fa_radar_scan.valid) {
        static const char msg[] = "[FA-WIN] warn: FA_RADAR_SCAN has no effect, Radar::scanSector not supported\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }
    memset(&rscan_stats, 0, sizeof(rscan_stats));
    rscan_diag_tid = 0;
    if (fa_rscan_install_mode(&fa_radar_scan, cfg_radar_scan)) {
        radar_scan_active = 1;
        if (fa_2128 && cfg_radar_queue && cfg_radar_scan == 4) rq_install();
    }
}
