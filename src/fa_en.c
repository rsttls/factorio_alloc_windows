// ============================================================================
// ElectricSourceGroup AVX2 Bit-Identical Detours (FA_EN_OPT)
// Sparse Full-Power Energy Replay (FA_EN_SPARSE)
// Network-Scoped Parallel Electric Demand Window (FA_EN_WINDOW)
//
// Windows x64 port:
// - Uses MSVC's exact maxpd/minpd/maxsd/minsd operand order for 100%
//   bit-identical IEEE-754 results.
// - Uses VirtualAlloc/VirtualFree and Win32 CreateThread + RtlWaitOnAddress.
// - Uses zero hardcoded VAs or offsets (discovered via RTTI + machine decode).
// ============================================================================

typedef double (__cdecl *en_getdemand_fn)(void *);
typedef void   (__cdecl *en_usedemand_fn)(void *, double, void *);
typedef void   (__cdecl *en_enm_upd_fn)(void *, uint32_t);
typedef float *(__cdecl *en_flatmap_sub_fn)(void *, const void *);

static en_getdemand_fn en_orig_getdemand;
static en_usedemand_fn en_orig_usedemand;
static en_enm_upd_fn   en_orig_enm_upd;

static uint64_t en_stat_gd_blocks;
static uint64_t en_stat_gd_zero_blocks;
static uint64_t en_stat_ud_blocks;
static uint64_t en_stat_ud_skip_blocks;

// Forward declaration for parallel window bridge
static int fa_esg_gd_window_try_cur(void *g_ptr, int zero_skip, double *out_sum);

// Note: Plain static inline (no target("no-avx")) so AVX2 functions can call safely.
static inline int fa_en_is_dbl_max(double x) {
    return x == DBL_MAX;
}

static inline int fa_en_is_one(double x) {
    return x == 1.0;
}

FA_AVX2_INLINE
double fa_esg_getdemand_impl(void *g_ptr, int zero_skip, int do_pf) {
    if (en_window_par_active) {
        double wsum = 0.0;
        if (fa_esg_gd_window_try_cur(g_ptr, zero_skip, &wsum)) {
            return wsum;
        }
    }
    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t da_off  = fa_en.drain_applied_off;
    const uint32_t dr_off  = fa_en.drain_off;
    const uint32_t vb_off  = fa_en.var_buf_off;
    const uint32_t lim_off = fa_en.limit_off;
    const uint32_t sb_off  = fa_en.sources_beg_off;
    const uint32_t se_off  = fa_en.sources_end_off;
    const uint32_t dt_off  = fa_en.demand_total_off;
    const uint32_t buf_off = fa_en.src_buf_off;

    if (*(g + vb_off) != 0) {
        return en_orig_getdemand(g_ptr);
    }

    double drain = (*(g + da_off) != 0) ? 0.0 : *(const double *)(g + dr_off);
    double limit = *(const double *)(g + lim_off);
    uint8_t *p   = *(uint8_t **)(g + sb_off);
    uint8_t *end = *(uint8_t **)(g + se_off);
    double sum   = 0.0;

    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);
    const int is_dbl_max = fa_en_is_dbl_max(limit);

    if (is_dbl_max) {
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            // MSVC operand order: maxsd(0.0, buf - drain)
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vd  = _mm256_sub_pd(vbsz, vt2);
            if (zero_skip) {
                if (_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    if (cfg_stats >= 2) {
                        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_gd_blocks, 1ULL);
                        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_gd_zero_blocks, 1ULL);
                    }
                } else {
                    if (cfg_stats >= 2) {
                        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_gd_blocks, 1ULL);
                    }
                    double d[4];
                    _mm256_storeu_pd(d, vd);
                    sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
                }
            } else {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            sum += (s - t2);
            p += 48;
        }
    } else {
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1 = _mm256_sub_pd(vbuf, vdrain);
            // MSVC operand order: maxsd(0.0, buf - drain), minsd(bsz - t2, limit)
            __m256d vt2 = _mm256_max_pd(vzero, vt1);
            __m256d vd  = _mm256_min_pd(_mm256_sub_pd(vbsz, vt2), vlimit);
            if (zero_skip) {
                if (_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                    if (cfg_stats >= 2) {
                        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_gd_blocks, 1ULL);
                        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_gd_zero_blocks, 1ULL);
                    }
                } else {
                    if (cfg_stats >= 2) {
                        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_gd_blocks, 1ULL);
                    }
                    double d[4];
                    _mm256_storeu_pd(d, vd);
                    sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
                }
            } else {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double d  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s - t2), _mm_set_sd(limit)));
            sum += d;
            p += 48;
        }
    }

    *(double *)(g + dt_off) = sum;
    return sum;
}

FA_AVX2_INLINE
void fa_esg_ud_store_if_changed(uint8_t *p, uint32_t buf_off, double old_b, double new_b) {
    uint64_t ob = 0, nb = 0;
    memcpy(&ob, &old_b, 8);
    memcpy(&nb, &new_b, 8);
    if (ob != nb) {
        *(double *)(p + buf_off) = new_b;
    }
}

FA_AVX2_INLINE
void fa_esg_ud_condstore_4(uint8_t *p, uint32_t buf_off, __m256d vold, __m256d vnew) {
    __m256i diff = _mm256_xor_si256(_mm256_castpd_si256(vold), _mm256_castpd_si256(vnew));
    if (_mm256_testz_si256(diff, diff)) {
        if (cfg_stats >= 2) {
            fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_ud_blocks, 1ULL);
            fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_ud_skip_blocks, 1ULL);
        }
        return;
    }
    if (cfg_stats >= 2) {
        fa_simd_atomic_fetch_add_u64_relaxed(&en_stat_ud_blocks, 1ULL);
    }
    double nb[4], ob[4];
    _mm256_storeu_pd(ob, vold);
    _mm256_storeu_pd(nb, vnew);
    fa_esg_ud_store_if_changed(p,       buf_off, ob[0], nb[0]);
    fa_esg_ud_store_if_changed(p + 48,  buf_off, ob[1], nb[1]);
    fa_esg_ud_store_if_changed(p + 96,  buf_off, ob[2], nb[2]);
    fa_esg_ud_store_if_changed(p + 144, buf_off, ob[3], nb[3]);
}

FA_AVX2_INLINE
void fa_esg_usedemand_impl(void *g_ptr, double factor, void *stats_ptr, int skip_eq, int do_pf) {
    uint8_t *g = (uint8_t *)g_ptr;
    const uint32_t da_off  = fa_en.drain_applied_off;
    const uint32_t dr_off  = fa_en.drain_off;
    const uint32_t vb_off  = fa_en.var_buf_off;
    const uint32_t lim_off = fa_en.limit_off;
    const uint32_t sb_off  = fa_en.sources_beg_off;
    const uint32_t se_off  = fa_en.sources_end_off;
    const uint32_t dt_off  = fa_en.demand_total_off;
    const uint32_t buf_off = fa_en.src_buf_off;

    if (factor <= 1e-9) return;
    if (*(g + vb_off) != 0) {
        en_orig_usedemand(g_ptr, factor, stats_ptr);
        return;
    }

    double drain = (*(g + da_off) != 0) ? 0.0 : *(const double *)(g + dr_off);
    double limit = *(const double *)(g + lim_off);
    uint8_t *p   = *(uint8_t **)(g + sb_off);
    uint8_t *end = *(uint8_t **)(g + se_off);

    const int is_dbl_max = fa_en_is_dbl_max(limit);
    const int is_fac_one = fa_en_is_one(factor);
    const __m256d vdrain  = _mm256_set1_pd(drain);
    const __m256d vzero   = _mm256_setzero_pd();
    const __m256d vlimit  = _mm256_set1_pd(limit);
    const __m256d vfactor = _mm256_set1_pd(factor);

    if (is_dbl_max && is_fac_one) {
        if (!skip_eq) {
            while (p < end) {
                *(double *)(p + buf_off) = *(const double *)(p + buf_off + 8);
                p += 48;
            }
        } else {
            while (p + 192 <= end) {
                if (do_pf) {
                    _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                    _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
                }
                __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
                __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
                __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
                __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
                __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
                __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
                __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
                __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vbsz);
                p += 192;
            }
            while (p < end) {
                double b = *(const double *)(p + buf_off);
                double s = *(const double *)(p + buf_off + 8);
                fa_esg_ud_store_if_changed(p, buf_off, b, s);
                p += 48;
            }
        }
    } else if (!is_dbl_max && is_fac_one) {
        // MSVC: t1=b-drain; t2=max(0,t1); t3=t2+limit; new=min(bsz,t3)
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vt3  = _mm256_add_pd(vt2, vlimit);
            __m256d vnew = _mm256_min_pd(vbsz, vt3);
            if (skip_eq) {
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
            } else {
                double nb[4];
                _mm256_storeu_pd(nb, vnew);
                *(double *)(p + buf_off)       = nb[0];
                *(double *)(p + 48 + buf_off)  = nb[1];
                *(double *)(p + 96 + buf_off)  = nb[2];
                *(double *)(p + 144 + buf_off) = nb[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = t2 + limit;
            double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), _mm_set_sd(t3)));
            if (skip_eq) fa_esg_ud_store_if_changed(p, buf_off, b, nb);
            else *(double *)(p + buf_off) = nb;
            p += 48;
        }
    } else if (is_dbl_max) {
        // MSVC: t1=b-drain; t2=max(0,t1); t3=bsz-t2; t4=t3*factor; t5=t4+t2; new=min(bsz,t5)
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vt3  = _mm256_sub_pd(vbsz, vt2);
            __m256d vt4  = _mm256_mul_pd(vt3, vfactor);
            __m256d vt5  = _mm256_add_pd(vt4, vt2);
            __m256d vnew = _mm256_min_pd(vbsz, vt5);
            if (skip_eq) {
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
            } else {
                double nb[4];
                _mm256_storeu_pd(nb, vnew);
                *(double *)(p + buf_off)       = nb[0];
                *(double *)(p + 48 + buf_off)  = nb[1];
                *(double *)(p + 96 + buf_off)  = nb[2];
                *(double *)(p + 144 + buf_off) = nb[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = s - t2;
            double t4 = t3 * factor;
            double t5 = t4 + t2;
            double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), _mm_set_sd(t5)));
            if (skip_eq) fa_esg_ud_store_if_changed(p, buf_off, b, nb);
            else *(double *)(p + buf_off) = nb;
            p += 48;
        }
    } else {
        // MSVC: t1=b-drain; t2=max(0,t1); t3=min(limit,bsz-t2); t4=t3*factor; t5=t4+t2; new=min(bsz,t5)
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vt3  = _mm256_min_pd(vlimit, _mm256_sub_pd(vbsz, vt2));
            __m256d vt4  = _mm256_mul_pd(vt3, vfactor);
            __m256d vt5  = _mm256_add_pd(vt4, vt2);
            __m256d vnew = _mm256_min_pd(vbsz, vt5);
            if (skip_eq) {
                fa_esg_ud_condstore_4(p, buf_off, vbuf, vnew);
            } else {
                double nb[4];
                _mm256_storeu_pd(nb, vnew);
                *(double *)(p + buf_off)       = nb[0];
                *(double *)(p + 48 + buf_off)  = nb[1];
                *(double *)(p + 96 + buf_off)  = nb[2];
                *(double *)(p + 144 + buf_off) = nb[3];
            }
            p += 192;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(limit), _mm_set_sd(s - t2)));
            double t4 = t3 * factor;
            double t5 = t4 + t2;
            double nb = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s), _mm_set_sd(t5)));
            if (skip_eq) fa_esg_ud_store_if_changed(p, buf_off, b, nb);
            else *(double *)(p + buf_off) = nb;
            p += 48;
        }
    }

    *(g + da_off) = 1;
    double used = *(const double *)(g + dt_off) * factor;
    en_flatmap_sub_fn add_fn = (en_flatmap_sub_fn)fa_en.stats_add_fn;
    float *slot = add_fn(stats_ptr, g + fa_en.stats_id_off);
    *slot = (float)used + *slot;
    *(double *)(g + dt_off) = -1.0;
}

FA_AVX2_FN static double __cdecl fa_esg_gd_m1(void *g) { return fa_esg_getdemand_impl(g, 0, 1); }
FA_AVX2_FN static double __cdecl fa_esg_gd_m2(void *g) { return fa_esg_getdemand_impl(g, 1, 1); }
FA_AVX2_FN static double __cdecl fa_esg_gd_m3(void *g) { return fa_esg_getdemand_impl(g, 1, 0); }

FA_AVX2_FN static void __cdecl fa_esg_ud_m1(void *g, double f, void *s) { fa_esg_usedemand_impl(g, f, s, 0, 1); }
FA_AVX2_FN static void __cdecl fa_esg_ud_m2(void *g, double f, void *s) { fa_esg_usedemand_impl(g, f, s, 1, 1); }
FA_AVX2_FN static void __cdecl fa_esg_ud_m3(void *g, double f, void *s) { fa_esg_usedemand_impl(g, f, s, 1, 0); }

// ============================================================================
// FA_EN_SPARSE — Sparse Full-Power Energy Updates
// ============================================================================
#define EN_SP_TABLE_SIZE    4096U
#define EN_SP_TABLE_MASK    (EN_SP_TABLE_SIZE - 1U)
#define EN_SP_TABLE_MAX_USE 2048U
#define EN_SP_INIT_LOG_CAP  (1U << 20)
#define EN_SP_MAX_LOG_CAP   (1U << 22)
#define EN_SP_TOMBSTONE     ((void *)(uintptr_t)1)
#define EN_WIN_MAX_ITEMS    256U
#define EN_WIN_MAX_HELPERS  3U
#define EN_WIN_LOG_CAP      524288U

typedef struct {
    void    *g;
    uint8_t *beg;
    uint8_t *end;
    uint64_t drain_bits;
    uint64_t limit_bits;
    uint32_t log_off;
    uint32_t nblocks;
    uint32_t nchanged;
    uint8_t  is_dbl_max;
    uint8_t  too_dense;
    uint8_t  from_worker;
    uint8_t  pad;
} EnSparseSlot;

typedef struct {
    EnSparseSlot   table[EN_SP_TABLE_SIZE];
    uint32_t       table_used;
    uint32_t       pending_live;
    uint32_t      *log_buf;
    uint32_t       log_cap;
    uint32_t       log_len;
    int            depth;
    // Mode B window cursor state
    void          *win_cur_mgr;
    int            win_walked;
    const uint8_t *win_next_net;
    const uint8_t *win_cur_net;
    const uint8_t *win_cur_sub;
    void *const   *win_cur_gp;
    void          *win_active_groups[EN_WIN_MAX_ITEMS];
    uint32_t       win_active_cnt;
    uint32_t       win_active_pos;
    void          *win_skip_groups[EN_WIN_MAX_ITEMS];
    uint32_t       win_skip_cnt;
    uint32_t       win_skip_pos;
} EnSparseCtx;

static FA_TLS EnSparseCtx *tls_en_sp_ctx;
#ifdef FA_TLS_GET
  #define tls_en_sp_ctx FA_TLS_GET(tls_en_sp_ctx)
#endif

static uint64_t en_sp_stat_replay_groups;
static uint64_t en_sp_stat_replay_blocks;
static uint64_t en_sp_stat_replay_ch_blocks;
static uint64_t en_sp_stat_too_dense;
static uint64_t en_sp_stat_too_dense_blocks;
static uint64_t en_sp_stat_unconsumed;
static uint64_t en_sp_stat_fb_not_found;
static uint64_t en_sp_stat_fb_factor_lt1;
static uint64_t en_sp_stat_fb_varbuf;
static uint64_t en_sp_stat_fb_param;

static inline uint32_t en_sp_hash(const void *g) {
    uint64_t x = (uint64_t)(uintptr_t)g;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (uint32_t)x;
}

static void en_sp_reset_table(EnSparseCtx *ctx) {
    if (ctx->table_used > 0U) {
        memset(ctx->table, 0, sizeof(ctx->table));
        ctx->table_used = 0U;
    }
    ctx->pending_live = 0U;
    ctx->log_len = 0U;
}

static EnSparseCtx *en_sp_get_ctx(void) {
    EnSparseCtx *ctx = tls_en_sp_ctx;
    if (ctx) return ctx;
    ctx = (EnSparseCtx *)VirtualAlloc(NULL, sizeof(EnSparseCtx),
                                      MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!ctx) return NULL;
    ctx->log_buf = (uint32_t *)VirtualAlloc(NULL, (size_t)EN_SP_INIT_LOG_CAP * sizeof(uint32_t),
                                            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!ctx->log_buf) {
        VirtualFree(ctx, 0, MEM_RELEASE);
        return NULL;
    }
    ctx->log_cap = EN_SP_INIT_LOG_CAP;
    tls_en_sp_ctx = ctx;
    return ctx;
}

static int en_sp_ensure_log(EnSparseCtx *ctx, uint32_t need) {
    if (ctx->log_len + need <= ctx->log_cap) return 1;
    uint32_t ncap = ctx->log_cap;
    while (ncap < ctx->log_len + need) {
        if (ncap >= EN_SP_MAX_LOG_CAP) return 0;
        ncap <<= 1;
    }
    uint32_t *nb = (uint32_t *)VirtualAlloc(NULL, (size_t)ncap * sizeof(uint32_t),
                                            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!nb) return 0;
    if (ctx->log_len > 0U) memcpy(nb, ctx->log_buf, (size_t)ctx->log_len * sizeof(uint32_t));
    VirtualFree(ctx->log_buf, 0, MEM_RELEASE);
    ctx->log_buf = nb;
    ctx->log_cap = ncap;
    return 1;
}

static void en_sp_insert(EnSparseCtx *ctx, const EnSparseSlot *ent) {
    if (ctx->table_used >= EN_SP_TABLE_MAX_USE) return;
    uint32_t idx = en_sp_hash(ent->g) & EN_SP_TABLE_MASK;
    uint32_t first_tomb = EN_SP_TABLE_SIZE;
    for (uint32_t p = 0; p < 64U; p++) {
        void *cg = ctx->table[idx].g;
        if (cg == ent->g) {
            ctx->table[idx] = *ent;
            return;
        }
        if (cg == EN_SP_TOMBSTONE && first_tomb == EN_SP_TABLE_SIZE) {
            first_tomb = idx;
        }
        if (cg == NULL) {
            uint32_t dst = (first_tomb < EN_SP_TABLE_SIZE) ? first_tomb : idx;
            if (ctx->table[dst].g == NULL) ctx->table_used++;
            ctx->table[dst] = *ent;
            ctx->pending_live++;
            return;
        }
        idx = (idx + 1U) & EN_SP_TABLE_MASK;
    }
    if (first_tomb < EN_SP_TABLE_SIZE) {
        ctx->table[first_tomb] = *ent;
        ctx->pending_live++;
    }
}

static int en_sp_take(EnSparseCtx *ctx, const void *g, EnSparseSlot *out) {
    if (ctx->pending_live == 0U) return 0;
    uint32_t idx = en_sp_hash(g) & EN_SP_TABLE_MASK;
    for (uint32_t p = 0; p < 64U; p++) {
        void *cg = ctx->table[idx].g;
        if (cg == g) {
            *out = ctx->table[idx];
            ctx->table[idx].g = EN_SP_TOMBSTONE;
            if (ctx->pending_live > 0U) ctx->pending_live--;
            return 1;
        }
        if (cg == NULL) return 0;
        idx = (idx + 1U) & EN_SP_TABLE_MASK;
    }
    return 0;
}

static void en_sp_invalidate(EnSparseCtx *ctx, const void *g) {
    EnSparseSlot tmp;
    (void)en_sp_take(ctx, g, &tmp);
}

// ============================================================================
// FA_EN_WINDOW — Parallel Electric Demand Window (Win32 Threads + RtlWaitOnAddress)
// ============================================================================
typedef struct {
    void    *g;
    uint8_t *beg;
    uint8_t *end;
    double   drain;
    double   limit;
    uint64_t drain_bits;
    uint64_t limit_bits;
    uint32_t nblocks;
    uint8_t  is_dbl_max;
    uint8_t  pad[3];
} EnWinDesc;

typedef struct {
    double   sum;
    uint32_t log_off;
    uint32_t nchanged;
    uint8_t  too_dense;
    uint8_t  worker_id;
    uint8_t  pad[6];
} EnWinRes;

typedef struct FA_ALIGNED(64) EnWinHelper_s {
    HANDLE            thread;
    int               started;
    volatile uint32_t cmd_seq;
    volatile uint32_t done_seq;
    volatile uint32_t sleeping;
    uint32_t          n_assign;
    uint32_t          assign_idx[EN_WIN_MAX_ITEMS];
    uint32_t         *log_buf;
    uint32_t          log_cap;
} EnWinHelper;

typedef struct {
    int               n_helpers;
    int               init_failed;
    int               disabled;
    volatile int32_t  shutdown;
    volatile int32_t  phase_active;
    uint32_t          job_mxcsr;
    int               job_zero_skip;
    int               job_want_log;
    EnWinDesc         descs[EN_WIN_MAX_ITEMS];
    EnWinRes          results[EN_WIN_MAX_ITEMS];
    uint32_t         *owner_log_buf;
    EnWinHelper       helpers[EN_WIN_MAX_HELPERS];
} EnWinPool;

typedef struct {
    EnWinPool *pool;
    uint32_t   hid;
} EnWinHelperArg;

static EnWinPool      *en_win_pool;
static EnWinHelperArg  en_win_helper_args[EN_WIN_MAX_HELPERS];

static uint64_t par_stat_dispatches;
static uint64_t par_stat_grps;
static uint64_t par_stat_srcs;
static uint64_t par_stat_small_skip;
static uint64_t par_stat_desync;

FA_AVX2_FN
static void fa_esg_gd_scan_pure(const EnWinDesc *d, uint32_t *log_dst,
                                int zero_skip, int want_log, EnWinRes *out) {
    uint8_t *p = d->beg;
    uint8_t *end = d->end;
    const uint32_t buf_off = fa_en.src_buf_off;
    const double drain = d->drain;
    const double limit = d->limit;
    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);
    const uint32_t max_ch = (uint32_t)(((uint64_t)d->nblocks * (uint64_t)cfg_en_sparse_thresh) / 100ULL);
    int log_ok = want_log && (log_dst != NULL);
    uint32_t nch = 0U, bidx = 0U;
    double sum = 0.0;

    if (d->is_dbl_max) {
        while (p + 192 <= end) {
            _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
            _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vd   = _mm256_sub_pd(vbsz, vt2);
            if (!zero_skip || !_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                double dd[4];
                _mm256_storeu_pd(dd, vd);
                sum = (((sum + dd[0]) + dd[1]) + dd[2]) + dd[3];
            }
            if (log_ok) {
                __m256d vcmp = _mm256_cmp_pd(vbuf, vbsz, _CMP_NEQ_OQ);
                uint32_t m = (uint32_t)_mm256_movemask_pd(vcmp);
                if (m != 0U) {
                    if (nch >= max_ch) { log_ok = 0; }
                    else { log_dst[nch++] = (bidx << 4) | m; }
                }
            }
            p += 192;
            bidx++;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            sum += (s - t2);
            p += 48;
        }
    } else {
        while (p + 192 <= end) {
            _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
            _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vd   = _mm256_min_pd(_mm256_sub_pd(vbsz, vt2), vlimit);
            if (!zero_skip || !_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                double dd[4];
                _mm256_storeu_pd(dd, vd);
                sum = (((sum + dd[0]) + dd[1]) + dd[2]) + dd[3];
            }
            if (log_ok) {
                __m256d vnew = _mm256_min_pd(vbsz, _mm256_add_pd(vt2, vlimit));
                __m256d vcmp = _mm256_cmp_pd(vbuf, vnew, _CMP_NEQ_OQ);
                uint32_t m = (uint32_t)_mm256_movemask_pd(vcmp);
                if (m != 0U) {
                    if (nch >= max_ch) { log_ok = 0; }
                    else { log_dst[nch++] = (bidx << 4) | m; }
                }
            }
            p += 192;
            bidx++;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double dd = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s - t2), _mm_set_sd(limit)));
            sum += dd;
            p += 48;
        }
    }

    out->sum       = sum;
    out->log_off   = 0U;
    out->nchanged  = log_ok ? nch : 0U;
    out->too_dense = (uint8_t)(!log_ok);
    out->worker_id = 0U;
}

FA_AVX2_FN
static DWORD WINAPI en_win_helper_main(LPVOID arg) {
    EnWinHelperArg *ha = (EnWinHelperArg *)arg;
    EnWinPool *p = ha->pool;
    uint32_t hid = ha->hid;
    EnWinHelper *h = &p->helpers[hid];
    uint32_t last_seq = 0U, spins = 0U;
    uint32_t my_mxcsr = _mm_getcsr();

    for (;;) {
        uint32_t seq;
        while ((seq = fa_simd_atomic_load_u32_acq(&h->cmd_seq)) == last_seq) {
            if (fa_simd_atomic_load_i32_acq(&p->shutdown)) return 0;
            if (fa_simd_atomic_load_i32_acq(&p->phase_active) == 0 || spins >= 8192U) {
                fa_simd_atomic_store_u32_seqcst(&h->sleeping, 1U);
                if (fa_simd_atomic_load_u32_seqcst(&h->cmd_seq) == last_seq &&
                    !fa_simd_atomic_load_i32_acq(&p->shutdown)) {
                    if (pRtlWaitOnAddress) {
                        uint32_t expected = last_seq;
                        pRtlWaitOnAddress(&h->cmd_seq, &expected, sizeof(uint32_t), NULL);
                    } else {
                        SwitchToThread();
                    }
                }
                fa_simd_atomic_store_u32_relaxed(&h->sleeping, 0U);
                spins = 0U;
            } else {
                _mm_pause();
                spins++;
            }
        }
        uint32_t jmx = p->job_mxcsr;
        if (jmx != my_mxcsr) { _mm_setcsr(jmx); my_mxcsr = jmx; }
        uint32_t log_used = 0U;
        for (uint32_t a = 0U; a < h->n_assign; a++) {
            uint32_t idx = h->assign_idx[a];
            const EnWinDesc *desc = &p->descs[idx];
            int can_l = p->job_want_log && (desc->nblocks + 1U <= h->log_cap - log_used);
            EnWinRes r;
            fa_esg_gd_scan_pure(desc, can_l ? (h->log_buf + log_used) : NULL,
                                p->job_zero_skip, can_l, &r);
            r.log_off = log_used;
            r.worker_id = (uint8_t)(hid + 1U);
            if (can_l && !r.too_dense) log_used += r.nchanged;
            p->results[idx] = r;
        }
        last_seq = seq;
        fa_simd_atomic_store_u32_rel(&h->done_seq, last_seq);
    }
}

static int en_win_mode_helpers(int mode) {
    if (mode == 4) return 2;
    if (mode == 5) return 3;
    return 1;
}

static EnWinPool *en_win_ensure_pool(int n_helpers) {
    EnWinPool *p = en_win_pool;
    if (p != NULL) return (p->init_failed || p->disabled) ? NULL : p;
    if (n_helpers < 1) n_helpers = 1;
    if (n_helpers > (int)EN_WIN_MAX_HELPERS) n_helpers = (int)EN_WIN_MAX_HELPERS;

    p = (EnWinPool *)VirtualAlloc(NULL, sizeof(EnWinPool),
                                  MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) return NULL;
    p->owner_log_buf = (uint32_t *)VirtualAlloc(NULL, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t),
                                                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p->owner_log_buf) {
        VirtualFree(p, 0, MEM_RELEASE);
        return NULL;
    }
    p->n_helpers = n_helpers;
    for (int i = 0; i < n_helpers; i++) {
        EnWinHelper *h = &p->helpers[i];
        h->log_buf = (uint32_t *)VirtualAlloc(NULL, (size_t)EN_WIN_LOG_CAP * sizeof(uint32_t),
                                              MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!h->log_buf) { p->init_failed = 1; break; }
        h->log_cap = EN_WIN_LOG_CAP;
        en_win_helper_args[i].pool = p;
        en_win_helper_args[i].hid  = (uint32_t)i;
        h->thread = CreateThread(NULL, 0, en_win_helper_main, &en_win_helper_args[i], 0, NULL);
        if (!h->thread) { p->init_failed = 1; break; }
        h->started = 1;
    }
    en_win_pool = p;
    if (p->init_failed) {
        fa_en_window_shutdown(0);
        p->init_failed = 1;
        return NULL;
    }
    return p;
}

static void fa_en_window_shutdown(int is_process_exit) {
    EnWinPool *p = en_win_pool;
    if (!p || is_process_exit) return;
    fa_atomic_store_i32(&p->shutdown, 1);
    fa_atomic_store_i32(&p->phase_active, 0);
    for (int i = 0; i < p->n_helpers; i++) {
        EnWinHelper *h = &p->helpers[i];
        if (!h->started || !h->thread) continue;
        fa_simd_atomic_fetch_add_u32_seqcst(&h->cmd_seq, 0U);
        if (pRtlWakeAddressSingle) pRtlWakeAddressSingle((PVOID)(uintptr_t)&h->cmd_seq);
        WaitForSingleObject(h->thread, 5000);
        CloseHandle(h->thread);
        h->thread = NULL;
        h->started = 0;
    }
}

static int en_win_fill_desc(void *g_ptr, EnWinDesc *out) {
    uint8_t *g = (uint8_t *)g_ptr;
    if (*(g + fa_en.var_buf_off) != 0) return 0;
    uint8_t *beg = *(uint8_t **)(g + fa_en.sources_beg_off);
    uint8_t *end = *(uint8_t **)(g + fa_en.sources_end_off);
    if (end < beg) return 0;
    uint32_t nsrc = (uint32_t)((size_t)(end - beg) / 48U);
    if (nsrc == 0U) return 0;
    double drain = (*(g + fa_en.drain_applied_off) != 0) ? 0.0 : *(const double *)(g + fa_en.drain_off);
    double limit = *(const double *)(g + fa_en.limit_off);
    out->g          = g_ptr;
    out->beg        = beg;
    out->end        = end;
    out->drain      = drain;
    out->limit      = limit;
    memcpy(&out->drain_bits, &drain, 8);
    memcpy(&out->limit_bits, &limit, 8);
    out->nblocks    = nsrc >> 2;
    out->is_dbl_max = (uint8_t)fa_en_is_dbl_max(limit);
    return 1;
}

static int en_win_sub_should_visit(const uint8_t *g, const uint8_t *sub_obj, const void *node_parent) {
    void *const *sb = *(void *const *const *)(g + fa_en.grp_subs_beg_off);
    void *const *se = *(void *const *const *)(g + fa_en.grp_subs_end_off);
    for (void *const *sp = sb; sp < se; sp++) {
        const uint8_t *cand = (const uint8_t *)*sp;
        if (cand == sub_obj) return 1;
        if (*(const void *const *)(cand + fa_en.sub_parent_off) == node_parent) return 0;
    }
    return 0;
}

static int en_win_commit_item(EnSparseCtx *ctx, EnWinPool *p, uint32_t idx, double *out_sum) {
    const EnWinDesc *desc = &p->descs[idx];
    const EnWinRes  *res  = &p->results[idx];
    uint8_t *g = (uint8_t *)desc->g;
    if (*(uint8_t **)(g + fa_en.sources_beg_off) != desc->beg ||
        *(uint8_t **)(g + fa_en.sources_end_off) != desc->end) {
        return 0;
    }
    *(double *)(g + fa_en.demand_total_off) = res->sum;
    *out_sum = res->sum;
    if (ctx && ctx->depth == 1 && cfg_en_sparse > 0) {
        EnSparseSlot ent;
        memset(&ent, 0, sizeof(ent));
        ent.g           = desc->g;
        ent.beg         = desc->beg;
        ent.end         = desc->end;
        ent.drain_bits  = desc->drain_bits;
        ent.limit_bits  = desc->limit_bits;
        ent.nblocks     = desc->nblocks;
        ent.is_dbl_max  = desc->is_dbl_max;
        ent.from_worker = res->worker_id;
        if (!res->too_dense && res->nchanged > 0U && en_sp_ensure_log(ctx, res->nchanged)) {
            const uint32_t *src = (res->worker_id == 0U)
                                      ? (p->owner_log_buf + res->log_off)
                                      : (p->helpers[res->worker_id - 1U].log_buf + res->log_off);
            memcpy(ctx->log_buf + ctx->log_len, src, (size_t)res->nchanged * sizeof(uint32_t));
            ent.log_off  = ctx->log_len;
            ent.nchanged = res->nchanged;
            ctx->log_len += res->nchanged;
        } else if (res->too_dense) {
            ent.too_dense = 1U;
        }
        en_sp_insert(ctx, &ent);
    }
    return 1;
}

static int fa_esg_gd_window_try(EnSparseCtx *ctx, void *g_ptr, int zero_skip, double *out_sum) {
    if (!ctx || ctx->depth != 1 || !ctx->win_cur_mgr || !fa_en.win_valid) return 0;
    EnWinPool *p = en_win_pool;

    // 1. Active window fast path
    if (ctx->win_active_pos < ctx->win_active_cnt) {
        if (p && ctx->win_active_groups[ctx->win_active_pos] == g_ptr) {
            if (en_win_commit_item(ctx, p, ctx->win_active_pos, out_sum)) {
                ctx->win_active_pos++;
                return 1;
            }
            ctx->win_active_pos = ctx->win_active_cnt;
            par_stat_desync++;
            return 0;
        }
        ctx->win_active_pos = ctx->win_active_cnt;
        par_stat_desync++;
        return 0;
    }

    // 2. Skip-window fast path
    if (ctx->win_skip_pos < ctx->win_skip_cnt) {
        if (ctx->win_skip_groups[ctx->win_skip_pos] == g_ptr) {
            ctx->win_skip_pos++;
            return 0;
        }
        ctx->win_skip_pos = ctx->win_skip_cnt;
    }

    // 3. Start new Mode B window at g_ptr
    EnWinDesc first;
    if (!en_win_fill_desc(g_ptr, &first)) return 0;
    p = en_win_ensure_pool(en_win_mode_helpers(cfg_en_window));
    if (!p) return 0;

    const uint8_t *mgr = (const uint8_t *)ctx->win_cur_mgr;
    const uint8_t *nets_sent = mgr + fa_en.mgr_nets_off;
    const uint8_t *net_node = ctx->win_next_net;
    const uint8_t *sub_node = ctx->win_cur_sub;
    void *const *gp = ctx->win_cur_gp;
    if (!net_node) {
        net_node = *(const uint8_t *const *)nets_sent;
        sub_node = NULL;
        gp = NULL;
    }

    int found = 0;
    for (uint32_t guard = 0U; net_node != nets_sent && guard < 1000000U; guard++) {
        if (!net_node) return 0;
        const uint8_t *subs_sent = net_node + fa_en.net_subs_off;
        if (!sub_node) sub_node = *(const uint8_t *const *)subs_sent;
        while (sub_node != subs_sent) {
            const uint8_t *sub_obj = sub_node + fa_en.sub_node_delta;
            void *const *sb = *(void *const *const *)(sub_obj + fa_en.sub_grps_beg_off);
            void *const *se = *(void *const *const *)(sub_obj + fa_en.sub_grps_end_off);
            if (!gp) gp = sb;
            while (gp < se) {
                void *cand = *gp;
                uint8_t prio = *((const uint8_t *)cand + fa_en.grp_prio_off);
                if (prio <= fa_en.prio_max && ((fa_en.prio_gd_mask >> prio) & 1U)) {
                    const void *node_parent = *(const void *const *)(sub_node + fa_en.node_parent_off);
                    if (en_win_sub_should_visit((const uint8_t *)cand, sub_obj, node_parent)) {
                        if (cand == g_ptr) { found = 1; break; }
                    }
                }
                gp++;
            }
            if (found) break;
            sub_node = *(const uint8_t *const *)sub_node;
            gp = NULL;
        }
        if (found) break;
        net_node = *(const uint8_t *const *)net_node;
        sub_node = NULL;
        gp = NULL;
    }
    if (!found) return 0;

    // Collect contiguous getDemand groups within the same network until a non-nocall group
    uint32_t cnt = 0U;
    uint64_t total_srcs = 0ULL;
    const uint8_t *subs_sent = net_node + fa_en.net_subs_off;
    while (sub_node != subs_sent && cnt < EN_WIN_MAX_ITEMS) {
        const uint8_t *sub_obj = sub_node + fa_en.sub_node_delta;
        void *const *sb = *(void *const *const *)(sub_obj + fa_en.sub_grps_beg_off);
        void *const *se = *(void *const *const *)(sub_obj + fa_en.sub_grps_end_off);
        if (!gp) gp = sb;
        int stop = 0;
        while (gp < se && cnt < EN_WIN_MAX_ITEMS) {
            void *cand = *gp;
            uint8_t prio = *((const uint8_t *)cand + fa_en.grp_prio_off);
            const void *node_parent = *(const void *const *)(sub_node + fa_en.node_parent_off);
            if (prio > fa_en.prio_max) { stop = 1; break; }
            if ((fa_en.prio_gd_mask >> prio) & 1U) {
                if (en_win_sub_should_visit((const uint8_t *)cand, sub_obj, node_parent)) {
                    EnWinDesc d;
                    if (!en_win_fill_desc(cand, &d)) { stop = 1; break; }
                    p->descs[cnt] = d;
                    total_srcs += (uint64_t)((size_t)(d.end - d.beg) / 48U);
                    cnt++;
                }
            } else if (!((fa_en.prio_nocall_mask >> prio) & 1U)) {
                stop = 1;
                break;
            }
            gp++;
        }
        if (stop) break;
        sub_node = *(const uint8_t *const *)sub_node;
        gp = NULL;
    }

    ctx->win_next_net = net_node;
    ctx->win_cur_sub  = sub_node;
    ctx->win_cur_gp   = gp;

    if (cnt < 2U || total_srcs < (uint64_t)cfg_en_window_min) {
        for (uint32_t i = 0U; i < cnt; i++) ctx->win_skip_groups[i] = p->descs[i].g;
        ctx->win_skip_cnt = cnt;
        ctx->win_skip_pos = 1U;
        par_stat_small_skip++;
        return 0;
    }

    // LPT greedy bin packing across owner (worker 0) + helpers (1..n_helpers)
    int n_workers = p->n_helpers + 1;
    uint64_t load[EN_WIN_MAX_HELPERS + 1] = {0};
    uint32_t owner_idx[EN_WIN_MAX_ITEMS];
    uint32_t owner_cnt = 0U;
    for (int h = 0; h < p->n_helpers; h++) p->helpers[h].n_assign = 0U;

    uint32_t order[EN_WIN_MAX_ITEMS];
    for (uint32_t i = 0U; i < cnt; i++) order[i] = i;
    for (uint32_t i = 1U; i < cnt; i++) {
        uint32_t key = order[i];
        uint32_t ksz = p->descs[key].nblocks;
        uint32_t j = i;
        while (j > 0U && p->descs[order[j - 1U]].nblocks < ksz) {
            order[j] = order[j - 1U];
            j--;
        }
        order[j] = key;
    }
    for (uint32_t i = 0U; i < cnt; i++) {
        uint32_t idx = order[i];
        int best_w = 0;
        for (int w = 1; w < n_workers; w++) {
            if (load[w] < load[best_w]) best_w = w;
        }
        load[best_w] += (uint64_t)p->descs[idx].nblocks + 1ULL;
        if (best_w == 0) {
            owner_idx[owner_cnt++] = idx;
        } else {
            EnWinHelper *hw = &p->helpers[best_w - 1];
            hw->assign_idx[hw->n_assign++] = idx;
        }
    }

    p->job_mxcsr     = _mm_getcsr();
    p->job_zero_skip = zero_skip;
    p->job_want_log  = (cfg_en_sparse > 0);
    fa_simd_atomic_store_u32_rel((volatile uint32_t *)&p->phase_active, 1U);

    uint32_t target_seq[EN_WIN_MAX_HELPERS];
    for (int h = 0; h < p->n_helpers; h++) {
        EnWinHelper *hw = &p->helpers[h];
        if (hw->n_assign == 0U) { target_seq[h] = 0U; continue; }
        target_seq[h] = fa_simd_atomic_fetch_add_u32_seqcst(&hw->cmd_seq, 1U) + 1U;
        if (fa_simd_atomic_load_u32_seqcst(&hw->sleeping) != 0U && pRtlWakeAddressSingle) {
            pRtlWakeAddressSingle((PVOID)(uintptr_t)&hw->cmd_seq);
        }
    }

    uint32_t log_used = 0U;
    for (uint32_t a = 0U; a < owner_cnt; a++) {
        uint32_t idx = owner_idx[a];
        const EnWinDesc *desc = &p->descs[idx];
        int can_l = p->job_want_log && (desc->nblocks + 1U <= EN_WIN_LOG_CAP - log_used);
        EnWinRes r;
        fa_esg_gd_scan_pure(desc, can_l ? (p->owner_log_buf + log_used) : NULL,
                            p->job_zero_skip, can_l, &r);
        r.log_off = log_used;
        r.worker_id = 0U;
        if (can_l && !r.too_dense) log_used += r.nchanged;
        p->results[idx] = r;
    }

    for (int h = 0; h < p->n_helpers; h++) {
        if (target_seq[h] == 0U) continue;
        EnWinHelper *hw = &p->helpers[h];
        while (fa_simd_atomic_load_u32_acq(&hw->done_seq) != target_seq[h]) {
            _mm_pause();
        }
    }

    for (uint32_t i = 0U; i < cnt; i++) ctx->win_active_groups[i] = p->descs[i].g;
    ctx->win_active_cnt = cnt;
    ctx->win_active_pos = 1U;
    par_stat_dispatches++;
    par_stat_grps += cnt;
    par_stat_srcs += total_srcs;
    return en_win_commit_item(ctx, p, 0U, out_sum);
}

static int fa_esg_gd_window_try_cur(void *g_ptr, int zero_skip, double *out_sum) {
    return fa_esg_gd_window_try(tls_en_sp_ctx, g_ptr, zero_skip, out_sum);
}

// ============================================================================
// Sparse getDemand / useDemand / ENM::update wrapper
// ============================================================================
static void __cdecl fa_enm_update_wrap(void *mgr, uint32_t tick) {
    if (en_window_par_active &&
        fa_simd_atomic_load_u8_relaxed((volatile uint8_t *)mgr + fa_en.mgr_busy_off) != 0) {
        en_orig_enm_upd(mgr, tick);
        return;
    }
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (!ctx) {
        en_orig_enm_upd(mgr, tick);
        return;
    }
    ctx->depth++;
    if (ctx->depth == 1) {
        en_sp_reset_table(ctx);
        ctx->win_cur_mgr    = mgr;
        ctx->win_walked     = 0;
        ctx->win_next_net   = NULL;
        ctx->win_cur_net    = NULL;
        ctx->win_cur_sub    = NULL;
        ctx->win_cur_gp     = NULL;
        ctx->win_active_cnt = 0U;
        ctx->win_active_pos = 0U;
        ctx->win_skip_cnt   = 0U;
        ctx->win_skip_pos   = 0U;
    }
    en_orig_enm_upd(mgr, tick);
    if (ctx->depth == 1) {
        if (en_window_par_active && en_win_pool != NULL) {
            fa_atomic_store_i32(&en_win_pool->phase_active, 0);
        }
        ctx->win_cur_mgr    = NULL;
        ctx->win_active_cnt = 0U;
        ctx->win_skip_cnt   = 0U;
        if (cfg_stats >= 2 && ctx->pending_live > 0U) {
            fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_unconsumed, (uint64_t)ctx->pending_live);
        }
        en_sp_reset_table(ctx);
    }
    ctx->depth--;
}

FA_AVX2_INLINE
double fa_esg_gd_sparse_impl(void *g_ptr, int zero_skip, int do_pf) {
    if (en_window_par_active) {
        double wsum = 0.0;
        if (fa_esg_gd_window_try_cur(g_ptr, zero_skip, &wsum)) {
            return wsum;
        }
    }
    EnSparseCtx *ctx = tls_en_sp_ctx;
    uint8_t *g = (uint8_t *)g_ptr;
    if (*(g + fa_en.var_buf_off) != 0) {
        if (ctx && ctx->depth == 1) en_sp_invalidate(ctx, g_ptr);
        return en_orig_getdemand(g_ptr);
    }
    if (!ctx || ctx->depth != 1) {
        return fa_esg_getdemand_impl(g_ptr, zero_skip, do_pf);
    }

    const uint32_t buf_off = fa_en.src_buf_off;
    double drain = (*(g + fa_en.drain_applied_off) != 0) ? 0.0 : *(const double *)(g + fa_en.drain_off);
    double limit = *(const double *)(g + fa_en.limit_off);
    uint8_t *beg = *(uint8_t **)(g + fa_en.sources_beg_off);
    uint8_t *end = *(uint8_t **)(g + fa_en.sources_end_off);
    uint8_t *p   = beg;
    double sum   = 0.0;

    const int is_dbl_max = fa_en_is_dbl_max(limit);
    const uint32_t nsrc = (end > beg) ? (uint32_t)((size_t)(end - beg) / 48U) : 0U;
    const uint32_t nblocks = nsrc >> 2;
    const uint32_t max_ch = (uint32_t)(((uint64_t)nblocks * (uint64_t)cfg_en_sparse_thresh) / 100ULL);
    int log_ok = (nblocks > 0U) && en_sp_ensure_log(ctx, max_ch + 1U);
    uint32_t log_start = ctx->log_len;
    uint32_t nch = 0U, bidx = 0U;

    const __m256d vdrain = _mm256_set1_pd(drain);
    const __m256d vzero  = _mm256_setzero_pd();
    const __m256d vlimit = _mm256_set1_pd(limit);

    if (is_dbl_max) {
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vd   = _mm256_sub_pd(vbsz, vt2);
            if (!zero_skip || !_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            if (log_ok) {
                __m256d vcmp = _mm256_cmp_pd(vbuf, vbsz, _CMP_NEQ_OQ);
                uint32_t m = (uint32_t)_mm256_movemask_pd(vcmp);
                if (m != 0U) {
                    if (nch >= max_ch) { log_ok = 0; }
                    else { ctx->log_buf[log_start + nch++] = (bidx << 4) | m; }
                }
            }
            p += 192;
            bidx++;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            sum += (s - t2);
            p += 48;
        }
    } else {
        while (p + 192 <= end) {
            if (do_pf) {
                _mm_prefetch((const char *)(p + 768), _MM_HINT_T0);
                _mm_prefetch((const char *)(p + 896), _MM_HINT_T0);
            }
            __m128d p0 = _mm_loadu_pd((const double *)(p + buf_off));
            __m128d p1 = _mm_loadu_pd((const double *)(p + 48 + buf_off));
            __m128d p2 = _mm_loadu_pd((const double *)(p + 96 + buf_off));
            __m128d p3 = _mm_loadu_pd((const double *)(p + 144 + buf_off));
            __m256d a02 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p0), p2, 1);
            __m256d a13 = _mm256_insertf128_pd(_mm256_castpd128_pd256(p1), p3, 1);
            __m256d vbuf = _mm256_unpacklo_pd(a02, a13);
            __m256d vbsz = _mm256_unpackhi_pd(a02, a13);
            __m256d vt1  = _mm256_sub_pd(vbuf, vdrain);
            __m256d vt2  = _mm256_max_pd(vzero, vt1);
            __m256d vd   = _mm256_min_pd(_mm256_sub_pd(vbsz, vt2), vlimit);
            if (!zero_skip || !_mm256_testz_si256(_mm256_castpd_si256(vd), _mm256_castpd_si256(vd))) {
                double d[4];
                _mm256_storeu_pd(d, vd);
                sum = (((sum + d[0]) + d[1]) + d[2]) + d[3];
            }
            if (log_ok) {
                __m256d vnew = _mm256_min_pd(vbsz, _mm256_add_pd(vt2, vlimit));
                __m256d vcmp = _mm256_cmp_pd(vbuf, vnew, _CMP_NEQ_OQ);
                uint32_t m = (uint32_t)_mm256_movemask_pd(vcmp);
                if (m != 0U) {
                    if (nch >= max_ch) { log_ok = 0; }
                    else { ctx->log_buf[log_start + nch++] = (bidx << 4) | m; }
                }
            }
            p += 192;
            bidx++;
        }
        while (p < end) {
            double b = *(const double *)(p + buf_off);
            double s = *(const double *)(p + buf_off + 8);
            double t1 = b - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double d  = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(s - t2), _mm_set_sd(limit)));
            sum += d;
            p += 48;
        }
    }

    *(double *)(g + fa_en.demand_total_off) = sum;
    EnSparseSlot ent;
    memset(&ent, 0, sizeof(ent));
    ent.g          = g_ptr;
    ent.beg        = beg;
    ent.end        = end;
    ent.nblocks    = nblocks;
    ent.is_dbl_max = (uint8_t)is_dbl_max;
    memcpy(&ent.drain_bits, &drain, 8);
    memcpy(&ent.limit_bits, &limit, 8);
    if (log_ok) {
        ent.log_off  = log_start;
        ent.nchanged = nch;
        ctx->log_len = log_start + nch;
    } else {
        ent.too_dense = 1U;
    }
    en_sp_insert(ctx, &ent);
    return sum;
}

FA_AVX2_INLINE
void fa_esg_ud_sparse_impl(void *g_ptr, double factor, void *stats_ptr, int skip_eq, int do_pf) {
    if (factor <= 1e-9) return;
    uint8_t *g = (uint8_t *)g_ptr;
    if (*(g + fa_en.var_buf_off) != 0) {
        if (cfg_stats >= 2) fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_fb_varbuf, 1ULL);
        en_orig_usedemand(g_ptr, factor, stats_ptr);
        return;
    }
    EnSparseCtx *ctx = tls_en_sp_ctx;
    if (!ctx || ctx->depth != 1 || !fa_en_is_one(factor)) {
        if (cfg_stats >= 2 && !fa_en_is_one(factor)) {
            fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_fb_factor_lt1, 1ULL);
        }
        fa_esg_usedemand_impl(g_ptr, factor, stats_ptr, skip_eq, do_pf);
        return;
    }

    EnSparseSlot ent;
    if (!en_sp_take(ctx, g_ptr, &ent)) {
        if (cfg_stats >= 2) fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_fb_not_found, 1ULL);
        fa_esg_usedemand_impl(g_ptr, factor, stats_ptr, skip_eq, do_pf);
        return;
    }

    double drain = (*(g + fa_en.drain_applied_off) != 0) ? 0.0 : *(const double *)(g + fa_en.drain_off);
    double limit = *(const double *)(g + fa_en.limit_off);
    uint8_t *beg = *(uint8_t **)(g + fa_en.sources_beg_off);
    uint8_t *end = *(uint8_t **)(g + fa_en.sources_end_off);
    uint64_t db = 0, lb = 0;
    memcpy(&db, &drain, 8);
    memcpy(&lb, &limit, 8);

    if (beg != ent.beg || end != ent.end || db != ent.drain_bits || lb != ent.limit_bits) {
        if (cfg_stats >= 2) fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_fb_param, 1ULL);
        fa_esg_usedemand_impl(g_ptr, factor, stats_ptr, skip_eq, do_pf);
        return;
    }
    if (ent.too_dense) {
        if (cfg_stats >= 2) {
            fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_too_dense, 1ULL);
            fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_too_dense_blocks, (uint64_t)ent.nblocks);
        }
        fa_esg_usedemand_impl(g_ptr, factor, stats_ptr, skip_eq, do_pf);
        return;
    }

    const uint32_t buf_off = fa_en.src_buf_off;
    const uint32_t *log = ctx->log_buf + ent.log_off;
    const uint32_t nch = ent.nchanged;
    for (uint32_t i = 0U; i < nch; i++) {
        if (do_pf && i + 20U < nch) {
            uint32_t pb = log[i + 20U] >> 4;
            _mm_prefetch((const char *)(beg + (size_t)pb * 192U + buf_off), _MM_HINT_T0);
        }
        uint32_t rec = log[i];
        uint32_t b = rec >> 4;
        uint32_t m = rec & 15U;
        uint8_t *bp = beg + (size_t)b * 192U;
        if (ent.is_dbl_max) {
            if (m & 1U) *(double *)(bp + buf_off)       = *(const double *)(bp + buf_off + 8);
            if (m & 2U) *(double *)(bp + 48 + buf_off)  = *(const double *)(bp + 48 + buf_off + 8);
            if (m & 4U) *(double *)(bp + 96 + buf_off)  = *(const double *)(bp + 96 + buf_off + 8);
            if (m & 8U) *(double *)(bp + 144 + buf_off) = *(const double *)(bp + 144 + buf_off + 8);
        } else {
            for (int l = 0; l < 4; l++) {
                if (!((m >> l) & 1U)) continue;
                uint8_t *lp = bp + (size_t)l * 48U;
                double bv = *(const double *)(lp + buf_off);
                double sv = *(const double *)(lp + buf_off + 8);
                double t1 = bv - drain;
                double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
                double t3 = t2 + limit;
                *(double *)(lp + buf_off) = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(sv), _mm_set_sd(t3)));
            }
        }
    }

    // Scalar tail (0..3 elements)
    uint8_t *tp = beg + (size_t)ent.nblocks * 192U;
    while (tp < end) {
        double bv = *(const double *)(tp + buf_off);
        double sv = *(const double *)(tp + buf_off + 8);
        if (ent.is_dbl_max) {
            *(double *)(tp + buf_off) = sv;
        } else {
            double t1 = bv - drain;
            double t2 = _mm_cvtsd_f64(_mm_max_sd(_mm_setzero_pd(), _mm_set_sd(t1)));
            double t3 = t2 + limit;
            *(double *)(tp + buf_off) = _mm_cvtsd_f64(_mm_min_sd(_mm_set_sd(sv), _mm_set_sd(t3)));
        }
        tp += 48;
    }

    if (cfg_stats >= 2) {
        fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_replay_groups, 1ULL);
        fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_replay_blocks, (uint64_t)ent.nblocks);
        fa_simd_atomic_fetch_add_u64_relaxed(&en_sp_stat_replay_ch_blocks, (uint64_t)nch);
    }

    *(g + fa_en.drain_applied_off) = 1;
    double used = *(const double *)(g + fa_en.demand_total_off) * factor;
    en_flatmap_sub_fn add_fn = (en_flatmap_sub_fn)fa_en.stats_add_fn;
    float *slot = add_fn(stats_ptr, g + fa_en.stats_id_off);
    *slot = (float)used + *slot;
    *(double *)(g + fa_en.demand_total_off) = -1.0;
}

FA_AVX2_FN static double __cdecl fa_esg_gd_sp_pf(void *g) { return fa_esg_gd_sparse_impl(g, 1, 1); }
FA_AVX2_FN static double __cdecl fa_esg_gd_sp_nopf(void *g) { return fa_esg_gd_sparse_impl(g, 1, 0); }
FA_AVX2_FN static void __cdecl fa_esg_ud_sp_pf(void *g, double f, void *s) { fa_esg_ud_sparse_impl(g, f, s, 1, 1); }
FA_AVX2_FN static void __cdecl fa_esg_ud_sp_nopf(void *g, double f, void *s) { fa_esg_ud_sparse_impl(g, f, s, 1, 0); }

static void fa_en_sparse_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!en_sparse_active && !en_detour_active) { buf[0] = '\0'; return; }
    snprintf(buf, cap,
             "[FA-WIN] en: gd_blk=%" PRIu64 " gd_zero=%" PRIu64 " ud_blk=%" PRIu64 " ud_skip=%" PRIu64
             " | sp: rep=%" PRIu64 "(%" PRIu64 "/%" PRIu64 " ch) dense=%" PRIu64 " uncons=%" PRIu64 "\n",
             fa_simd_atomic_load_u64_relaxed(&en_stat_gd_blocks),
             fa_simd_atomic_load_u64_relaxed(&en_stat_gd_zero_blocks),
             fa_simd_atomic_load_u64_relaxed(&en_stat_ud_blocks),
             fa_simd_atomic_load_u64_relaxed(&en_stat_ud_skip_blocks),
             fa_simd_atomic_load_u64_relaxed(&en_sp_stat_replay_groups),
             fa_simd_atomic_load_u64_relaxed(&en_sp_stat_replay_ch_blocks),
             fa_simd_atomic_load_u64_relaxed(&en_sp_stat_replay_blocks),
             fa_simd_atomic_load_u64_relaxed(&en_sp_stat_too_dense),
             fa_simd_atomic_load_u64_relaxed(&en_sp_stat_unconsumed));
}

static void fa_en_window_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!en_window_par_active) { buf[0] = '\0'; return; }
    snprintf(buf, cap,
             "[FA-WIN] enw: disp=%" PRIu64 " grps=%" PRIu64 " srcs=%" PRIu64
             " small=%" PRIu64 " desync=%" PRIu64 "\n",
             fa_simd_atomic_load_u64_relaxed(&par_stat_dispatches),
             fa_simd_atomic_load_u64_relaxed(&par_stat_grps),
             fa_simd_atomic_load_u64_relaxed(&par_stat_srcs),
             fa_simd_atomic_load_u64_relaxed(&par_stat_small_skip),
             fa_simd_atomic_load_u64_relaxed(&par_stat_desync));
}

static void install_en_detours(void) {
    if ((cfg_en_opt <= 0 && cfg_en_sparse <= 0 && cfg_en_window <= 0) || en_detour_active) return;
    if (!fa_has_avx2()) {
        static const char msg[] = "[FA-WIN] warn: FA_EN_OPT requires AVX2 CPU support\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }
    if (!exe_func_count || !discover_en(&fa_en) || !fa_en.valid) {
        static const char msg[] = "[FA-WIN] warn: FA_EN_OPT has no effect, ElectricSourceGroup layout not supported\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }

    en_orig_getdemand = (en_getdemand_fn)fa_build_trampoline(fa_en.gd_addr, fa_en.gd_len);
    en_orig_usedemand = (en_usedemand_fn)fa_build_trampoline(fa_en.ud_addr, fa_en.ud_len);
    if (!en_orig_getdemand || !en_orig_usedemand) return;

    int want_sparse = (cfg_en_sparse > 0 && fa_en.enm_valid && fa_en.enm_vtable_slot != NULL);
    int want_enm    = ((cfg_en_sparse > 0 || cfg_en_window > 0) && fa_en.enm_valid && fa_en.enm_vtable_slot != NULL);
    int want_win    = (cfg_en_window > 0 && want_enm && fa_en.win_valid);

    en_getdemand_fn gd_fn = NULL;
    en_usedemand_fn ud_fn = NULL;
    if (want_sparse) {
        int do_pf = (cfg_en_sparse != 3);
        gd_fn = do_pf ? fa_esg_gd_sp_pf : fa_esg_gd_sp_nopf;
        ud_fn = do_pf ? fa_esg_ud_sp_pf : fa_esg_ud_sp_nopf;
    } else if (cfg_en_opt == 1) {
        gd_fn = fa_esg_gd_m1; ud_fn = fa_esg_ud_m1;
    } else if (cfg_en_opt == 2) {
        gd_fn = fa_esg_gd_m2; ud_fn = fa_esg_ud_m2;
    } else if (cfg_en_opt == 3) {
        gd_fn = fa_esg_gd_m3; ud_fn = fa_esg_ud_m3;
    }
    if (!gd_fn || !ud_fn) return;

    if (want_enm) {
        en_orig_enm_upd = (en_enm_upd_fn)(*fa_en.enm_vtable_slot);
        patch_iat_entry((void **)fa_en.enm_vtable_slot, (void *)(uintptr_t)fa_enm_update_wrap, NULL);
        if (*fa_en.enm_vtable_slot == (uintptr_t)fa_enm_update_wrap) {
            if (want_sparse) en_sparse_active = 1;
            if (want_win) en_window_par_active = 1;
        }
    }
    if (fa_patch_entry_jmp(fa_en.gd_addr, (void *)(uintptr_t)gd_fn) &&
        fa_patch_entry_jmp(fa_en.ud_addr, (void *)(uintptr_t)ud_fn)) {
        en_detour_active = 1;
    }
}
