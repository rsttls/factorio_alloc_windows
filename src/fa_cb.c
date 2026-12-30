// ============================================================================
// Control Behavior Prefetching (FA_CB_OPT)
// Batched workers with a three stage prefetch pipeline
// ============================================================================

typedef enum { CB_FULL_T0, CB_FULL_NTA, CB_BATCH_ONLY } CbProfile;

typedef void (WINAPI *cb_update_fn)(void *, uint64_t, void *);
typedef void (WINAPI *cb_worker_fn)(void *, uint32_t);
typedef void (WINAPI *cb_finish_fn)(void *, size_t);

typedef struct {
    uintptr_t    vt;
    cb_update_fn real_fn;
    int32_t      delta;
    uint32_t     is_goocb;
    uint64_t     padding;
} CbVtEntry;
FA_STATIC_ASSERT(sizeof(CbVtEntry) == 32, cb_vt_entry_32b);

#define CB_VT_CACHE_SIZE 128U // the hash below returns 7 bits
static FA_TLS CbVtEntry cb_vt_cache[CB_VT_CACHE_SIZE];
#ifdef FA_TLS_GET
  #define cb_vt_cache FA_TLS_GET(cb_vt_cache)
#endif

static int cb_can_write_state(const FaCbmInfo *layout, int supported) {
    // Replace the final body hint only for the decoded state region.
    // A full line of separation also covers unaligned behavior bases.
    uint32_t state = layout->goocb_state_off;
    return supported && layout->goocb_valid && state >= 0x1c0U && state < 0x200U &&
           layout->goocb_red_off <= state - 64U && layout->goocb_grn_off <= state - 64U;
}

// The vtables have two entries and can lie 24 bytes apart, so all bits of the address count
FA_INLINE size_t cb_vt_slot(uintptr_t vt) {
    return (size_t)(((uint64_t)vt * 0x9E3779B97F4A7C15ULL) >> 57);
}

// The locator tells how far the start of the object is in front of the item
static CbVtEntry cb_lookup_vt(uintptr_t vt, CbVtEntry *cache, const FaCbmInfo *layout) {
    CbVtEntry *entry = &cache[cb_vt_slot(vt)];
    if (FA_LIKELY(entry->vt == vt)) return *entry;

    uintptr_t loc = ((const uintptr_t *)vt)[-1];
    uint32_t offset = exe_is_locator(loc) ? fa_read_u32((const uint8_t *)loc + 4) : 0;
    entry->vt       = vt;
    entry->real_fn  = ((const cb_update_fn *)vt)[layout->vt_idx];
    entry->delta    = (offset <= 4096U) ? -(int32_t)offset : 0;
    entry->is_goocb = layout->goocb_valid && entry->delta == layout->goocb_delta;
    return *entry;
}

typedef struct {
    uint8_t     *base;
    cb_update_fn fn;
} CbPending;

FA_INLINE void cb_prefetch_body(const void *p, CbProfile profile) {
    if (profile == CB_FULL_T0) fa_prefetch_t0(p);
    else fa_prefetch_nta(p);
}

FA_INLINE void cb_stage1(uint8_t *p, size_t slot, CbPending *ring, uint8_t *flags,
                         CbVtEntry *last, CbVtEntry *cache, const FaCbmInfo *layout,
                         CbProfile profile, int write_state) {
    uintptr_t vt = *(const uintptr_t *)p;
    if (FA_UNLIKELY(vt != last->vt)) *last = cb_lookup_vt(vt, cache, layout);
    uint8_t *b = p + last->delta;
    ring[slot].base = b;
    ring[slot].fn   = last->real_fn;
    flags[slot]     = (uint8_t)last->is_goocb;

    if (!last->is_goocb) {
        cb_prefetch_body(b, profile);
        if (last->delta < 0) {
            if (last->delta < -0x80) cb_prefetch_body(b + 0x80, profile);
            if (last->delta < -0x100) cb_prefetch_body(b + 0x100, profile);
        } else {
            cb_prefetch_body(b + 0x40, profile);
        }
        return;
    }

    const uint8_t *red = b + layout->goocb_red_off;
    const uint8_t *grn = b + layout->goocb_grn_off;
    cb_prefetch_body(b, profile);
    cb_prefetch_body(red, profile);
    if (((uintptr_t)red >> 6) != ((uintptr_t)grn >> 6)) cb_prefetch_body(grn, profile);
    cb_prefetch_body(b + 0x100, profile);
    cb_prefetch_body(b + 0x180, profile);
    if (write_state) fa_prefetch_write(b + layout->goocb_state_off);
    else cb_prefetch_body(b + 0x1c0, profile);
}

FA_INLINE void cb_stage2(size_t slot, const CbPending *ring, const uint8_t *flags, const FaCbmInfo *layout) {
    if (FA_LIKELY(flags[slot])) {
        const uint8_t *b = ring[slot].base;
        const void *red = *(const void *const *)(b + layout->goocb_red_off);
        const void *grn = *(const void *const *)(b + layout->goocb_grn_off);
        fa_prefetch_t0(red ? red : b);
        fa_prefetch_t0(grn ? grn : b);
    }
}

FA_INLINE void cb_dispatch(void *p, uint32_t vt_idx, uint64_t tick, void *out) {
    const cb_update_fn *vt = *(const cb_update_fn *const *)p;
    vt[vt_idx](p, tick, out);
}

// Each installed worker has one compile-time body profile.
// Keep the last vtable across batches, but only pending work needs ring slots.
FA_INLINE void cb_prefetch_batch(void *const *items, size_t len, size_t d1, size_t d2, size_t d3,
                                 CbVtEntry *last, CbVtEntry *cache, const FaCbmInfo *layout,
                                 uint64_t map_tick, void *mt_out, CbProfile profile, int write_state) {
    // Stage 1 writes k+d2 before dispatch reads k. Keep strictly more
    // than d2 slots, including for custom distances up to batch-1 (127).
    const size_t mask = d2 < 32U ? 31U : 127U;
    CbPending ring[128];
    uint8_t flags[128];

    for (size_t j = 0; j < d1 - d2; j++) {
        fa_prefetch_t0(items[j]);
    }
    for (size_t j = 0; j < d2 - d3; j++) {
        fa_prefetch_t0(items[j + (d1 - d2)]);
        cb_stage1((uint8_t *)items[j], j & mask, ring, flags, last, cache, layout, profile, write_state);
    }
    for (size_t j = 0; j < d3; j++) {
        fa_prefetch_t0(items[j + (d1 - d3)]);
        size_t idx = j + (d2 - d3);
        cb_stage1((uint8_t *)items[idx], idx & mask, ring, flags, last, cache, layout, profile, write_state);
        cb_stage2(j & mask, ring, flags, layout);
    }

    size_t steady_end = len - d1;
    for (size_t k = 0; k < steady_end; k++) {
        fa_prefetch_t0(items[k + d1]);
        cb_stage1((uint8_t *)items[k + d2], (k + d2) & mask, ring, flags, last, cache, layout, profile, write_state);
        cb_stage2((k + d3) & mask, ring, flags, layout);
        ring[k & mask].fn(items[k], map_tick, mt_out);
    }
    for (size_t k = steady_end; k < len; k++) {
        if (k + d2 < len) {
            cb_stage1((uint8_t *)items[k + d2], (k + d2) & mask, ring, flags, last, cache, layout, profile, write_state);
        }
        if (k + d3 < len) cb_stage2((k + d3) & mask, ring, flags, layout);
        ring[k & mask].fn(items[k], map_tick, mt_out);
    }
}

FA_INLINE void fa_cbm_update_impl(void *cbm_ptr, uint32_t worker_idx, CbProfile profile, int write_state) {
    // A worker uses one decoded layout across all indirect update calls.
    const FaCbmInfo layout = fa_cbm;
    uint8_t *cbm = (uint8_t *)cbm_ptr;
    void **begin = *(void ***)(cbm + layout.begin_off);
    void **end   = *(void ***)(cbm + layout.end_off);
    size_t count = (size_t)(end - begin);
    uint64_t map_tick = *(uint64_t *)(cbm + layout.tick_off);
    uint8_t *mt_out = *(uint8_t **)(cbm + layout.mt_out_off) + (size_t)worker_idx * layout.mt_stride;
    volatile uint64_t *atomic_idx = (volatile uint64_t *)(cbm + layout.atomic_off);
    cb_finish_fn finish_fn = (cb_finish_fn)layout.finish_addr;

    const size_t batch = (size_t)cfg_cb_batch;
    const size_t d1 = (size_t)cfg_cb_d1;
    const size_t d2 = (size_t)cfg_cb_d2;
    const size_t d3 = (size_t)cfg_cb_d3;

    CbVtEntry *cache = cb_vt_cache;
    CbVtEntry last = { 0, NULL, 0, 0, 0 };

    int skip_mode = cb_skip_active ? cb_skip.active_tick : 0;
    const int do_comb_drain = (skip_mode == 1 || skip_mode == 3) && (cb_skip.n_comb > 0U);
    if (skip_mode == 3) {
        begin = cb_skip.run_ptr;
        count = (size_t)cb_skip.n_run;
        skip_mode = 0;
    }

    if (FA_UNLIKELY(skip_mode == 1)) {
        const size_t n_alw = (size_t)cb_skip.n_always;
        const size_t n_wok = (size_t)cb_skip.n_woken;
        const size_t total = n_alw + n_wok;
        void *const *alw = cb_skip.always_items;
        void *const *wok = cb_skip.woken_items;
        for (;;) {
            size_t start = (size_t)fa_atomic_fetch_add_u64(atomic_idx, batch);
            if (start >= total) {
                finish_fn(mt_out, start);
                if (FA_UNLIKELY(do_comb_drain)) cb_skip_drain_combinators();
                return;
            }
            size_t len = total - start;
            if (len > batch) len = batch;
            if (start + len <= n_alw) {
                void *const *items = alw + start;
                if (profile == CB_BATCH_ONLY || len <= d1) {
                    for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch(items, len, d1, d2, d3, &last, cache, &layout, map_tick, mt_out, profile, write_state);
                }
            } else if (start >= n_alw) {
                void *const *items = wok + (start - n_alw);
                if (profile == CB_BATCH_ONLY || len <= d1) {
                    for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch(items, len, d1, d2, d3, &last, cache, &layout, map_tick, mt_out, profile, write_state);
                }
            } else {
                size_t len_a = n_alw - start;
                size_t len_w = len - len_a;
                void *const *items_a = alw + start;
                if (profile == CB_BATCH_ONLY || len_a <= d1) {
                    for (size_t k = 0; k < len_a; k++) cb_dispatch(items_a[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch(items_a, len_a, d1, d2, d3, &last, cache, &layout, map_tick, mt_out, profile, write_state);
                }
                if (profile == CB_BATCH_ONLY || len_w <= d1) {
                    for (size_t k = 0; k < len_w; k++) cb_dispatch(wok[k], layout.vt_idx, map_tick, mt_out);
                } else {
                    cb_prefetch_batch(wok, len_w, d1, d2, d3, &last, cache, &layout, map_tick, mt_out, profile, write_state);
                }
            }
            finish_fn(mt_out, start);
        }
    }

    if (FA_UNLIKELY(skip_mode == 2)) {
        CbSkipWorkerStats *sks = &cb_skip_wstats[worker_idx < 64U ? worker_idx : 63U];
        const uint8_t *sf = cb_skip.skip_flags;
        const uint8_t *sk = cb_skip.skip_kind;
        for (;;) {
            size_t start = (size_t)fa_atomic_fetch_add_u64(atomic_idx, batch);
            if (start >= count) {
                finish_fn(mt_out, start);
                return;
            }
            size_t len = count - start;
            if (len > batch) len = batch;
            for (size_t k = 0; k < len; k++) {
                void *item = begin[start + k];
                uint8_t fl = sf ? sf[start + k] : 0U;
                if (fl == 1U) {
                    uint8_t kind = sk ? sk[start + k] : CB_KIND_INS;
                    const FaCbSkipClassInfo *ci = &fa_cb_skip.classes[kind];
                    uint32_t osz = ci->obj_size;
                    if (ci->valid && osz > 0U && osz <= 1024U) {
                        uint8_t *base = (uint8_t *)item + ci->delta;
                        uint8_t snap[1024];
                        memcpy(snap, base, osz);
                        double *eptr = NULL;
                        double exp_e = 0.0;
                        if ((kind == CB_KIND_DEC || kind == CB_KIND_ARI) && fa_cb_skip.es_valid) {
                            const uint8_t *ent = cb_skip_ld_ptr(base + 0x8);
                            if (ent) {
                                const uint8_t *proto = cb_skip_ld_ptr(ent + 0x48);
                                const uint8_t *es    = cb_skip_ld_ptr(ent + 0xb8);
                                if (proto && es && *(const uintptr_t *)es == fa_cb_skip.elec_es_vtable) {
                                    eptr = (double *)(uintptr_t)(es + 0x20);
                                    double usage = 0.0;
                                    memcpy(&usage, proto + 0x718, 8);
                                    double cur_e = *eptr;
                                    double next_e = cur_e - usage;
                                    exp_e = (next_e >= 0.0) ? next_e : cur_e;
                                }
                            }
                        }
                        const void *mt_end_before = *(const void *const *)((const uint8_t *)mt_out + 8);
                        uint64_t t0 = fa_rdtsc();
                        cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                        sks->total_skipped_cyc += fa_rdtsc() - t0;
                        const void *mt_end_after = *(const void *const *)((const uint8_t *)mt_out + 8);
                        sks->shadow_checked++;
                        int mt_diff = (mt_end_after != mt_end_before);
                        int es_diff = (eptr != NULL) && (memcmp(&exp_e, eptr, 8) != 0);
                        int obj_diff = (memcmp(snap, base, osz) != 0);
                        if (mt_diff || es_diff || obj_diff) {
                            if (sks->shadow_mismatch == 0U) {
                                uint32_t off = es_diff ? 0xeeeeU : osz;
                                if (!es_diff && obj_diff) {
                                    for (uint32_t j = 0; j < osz; j++) {
                                        if (snap[j] != base[j]) { off = j; break; }
                                    }
                                }
                                sks->first_mm_kind = kind;
                                sks->first_mm_off  = off;
                                sks->first_mm_mt   = (uint32_t)mt_diff;
                            }
                            sks->shadow_mismatch++;
                        }
                    } else {
                        cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                    }
                } else if (fl == 2U) {
                    uint64_t t0 = fa_rdtsc();
                    cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                    sks->total_woken_cyc += fa_rdtsc() - t0;
                } else {
                    const uintptr_t *vt = *(const uintptr_t *const *)item;
                    uintptr_t fn = vt[layout.vt_idx];
                    uint64_t t0 = fa_rdtsc();
                    cb_dispatch(item, layout.vt_idx, map_tick, mt_out);
                    uint64_t dt = fa_rdtsc() - t0;
                    sks->total_always_cyc += dt;
                    uint32_t j = 0;
                    for (; j < sks->cls_count; j++) {
                        if (sks->cls[j].fn_addr == fn) {
                            sks->cls[j].count++;
                            sks->cls[j].cyc += dt;
                            break;
                        }
                    }
                    if (j == sks->cls_count && sks->cls_count < FA_CB_SKIP_MAX_DIAG) {
                        sks->cls[sks->cls_count].fn_addr = fn;
                        sks->cls[sks->cls_count].count   = 1ULL;
                        sks->cls[sks->cls_count].cyc     = dt;
                        sks->cls_count++;
                    }
                }
            }
            finish_fn(mt_out, start);
        }
    }

    for (;;) {
        size_t start = (size_t)fa_atomic_fetch_add_u64(atomic_idx, batch);
        if (start >= count) {
            finish_fn(mt_out, start);
            if (FA_UNLIKELY(do_comb_drain)) cb_skip_drain_combinators();
            return;
        }
        size_t len = count - start;
        if (len > batch) len = batch;
        void *const *items = begin + start;

        if (profile == CB_BATCH_ONLY || len <= d1) {
            for (size_t k = 0; k < len; k++) cb_dispatch(items[k], layout.vt_idx, map_tick, mt_out);
        } else {
            cb_prefetch_batch(items, len, d1, d2, d3, &last, cache, &layout, map_tick, mt_out, profile, write_state);
        }
        finish_fn(mt_out, start);
    }
}

// Only the selected worker is installed, so its loop does not test the settings
#define CB_WORKER(name, profile, state)                                               \
    static FA_WORKER_FN void WINAPI fa_cbm_update_##name(void *cbm, uint32_t worker) { \
        fa_cbm_update_impl(cbm, worker, profile, state);                              \
    }
CB_WORKER(batch_only, CB_BATCH_ONLY, 0)
CB_WORKER(full_t0, CB_FULL_T0, 0)
CB_WORKER(full_nta, CB_FULL_NTA, 0)
CB_WORKER(full_nta_write, CB_FULL_NTA, 1)
#undef CB_WORKER

static cb_worker_fn cb_select_update(const FaCbmInfo *layout) {
    if (cfg_cb_opt == 3) return fa_cbm_update_batch_only;
    if (cfg_cb_opt != 2) return fa_cbm_update_full_t0;
    if (cfg_cb_prefetchw && cb_can_write_state(layout, fa_has_prefetchw())) return fa_cbm_update_full_nta_write;
    return fa_cbm_update_full_nta;
}

static void install_cbm_worker(void) {
    if (cfg_cb_opt <= 0 || cb_detour_active) return;
    FaCbmInfo found;
    if (exe_func_count) {
        discover_cbm(&found);
    } else {
        memset(&found, 0, sizeof(found));
    }
    if (found.valid) {
        fa_cbm = found;
        cb_worker_fn update = cb_select_update(&found);
        patch_iat_entry((void **)found.slot, (void *)(uintptr_t)update, NULL);
        if (*found.slot == (uintptr_t)update) {
            cb_write_active  = (update == fa_cbm_update_full_nta_write);
            cb_detour_active = 1;
            return;
        }
    }
    // Shown without FA_STATS, a game update can switch the option off
    static const char msg[] = "[FA-WIN] warn: FA_CB_OPT has no effect, the update function of this program is not supported\n";
    write_stderr_raw(msg, sizeof(msg) - 1);
}
