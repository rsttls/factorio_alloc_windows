// Unity build of the allocator with test introspection, it sees every static
// in factorio_alloc_windows.c
#ifndef FA_TESTING
#define FA_TESTING
#endif
#include "../../factorio_alloc_windows.c"

#include "fa_test_api.h"

FA_EXPORT void __cdecl fa_test_info(FaTestInfo *out) {
    out->pool_live_pages = fa_atomic_load_u32(&pool_live_pages);
    out->pool_high_water = fa_atomic_load_u32(&pool_high_water);
    out->pool_committed  = fa_atomic_load_u64(&pool_4k_commit_bytes);
    out->next_arena      = fa_atomic_load_u16(&next_arena);
    out->os_count        = fa_atomic_load_u32(&os_count);
}

// Arena of a block, -1 for large blocks and -2 for memory outside of the pool
FA_EXPORT int __cdecl fa_test_arena_of(const void *p) {
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (!pool_base || off >= pool_size) return -2;
    const PageMeta *pm = &page_metas[page_metas[off >> PAGE_SHIFT].head_page];
    return pm->kind == KIND_SLAB_HEAD ? (int)pm->arena_id : -1;
}

static uint32_t test_bits(uint64_t w) {
    uint32_t n = 0;
    for (; w; w &= w - 1U) n++;
    return n;
}

static uint32_t test_arena_pages[MAX_ARENAS], test_arena_slabs[MAX_ARENAS];

static uint32_t test_check_pages(void) {
    uint32_t bad = 0, live = 0;
    memset(test_arena_pages, 0, sizeof(test_arena_pages));
    memset(test_arena_slabs, 0, sizeof(test_arena_slabs));
    for (uint32_t p = 0, n; p < pool_high_water; p += n) {
        const PageMeta *pm = &page_metas[p];
        int slab = (pm->kind == KIND_SLAB_HEAD), large = (pm->kind == KIND_LARGE_HEAD);
        n = slab ? pm->slab_pages : large ? pm->free_count : 1U;
        if (n == 0) return bad + 1U;
        if (!slab && pm->bm) bad++;
        if (!slab && !large && pm->kind != KIND_FREE) bad++;
        if (slab) {
            if (!pm->bm) {
                bad++;
            } else {
                uint32_t free_slots = 0;
                for (uint32_t w = 0; w < (pm->num_slots + 63U) / 64U; w++) free_slots += test_bits(pm->bm[w]);
                if (free_slots != pm->free_count || pm->arena_id >= next_arena) bad++;
                else {
                    test_arena_pages[pm->arena_id] += n;
                    test_arena_slabs[pm->arena_id]++;
                }
            }
        }
        for (uint32_t k = 0; k < n; k++) {
            const PageMeta *t = &page_metas[p + k];
            uint32_t chunk = (p + k) >> (COMMIT_CHUNK_SHIFT - PAGE_SHIFT);
            int is_free   = (int)((page_bm_l2[(p + k) >> 6] >> ((p + k) & 63U)) & 1U);
            int committed = (int)((commit_bm[chunk >> 6] >> (chunk & 63U)) & 1U);
            if (is_free != (pm->kind == KIND_FREE)) bad++;
            if (!is_free && !committed) bad++;
            if (k && (t->head_page != p || t->kind != (slab ? KIND_SLAB_TAIL : KIND_LARGE_TAIL))) bad++;
        }
        if (slab || large) live += n;
    }
    if (live != pool_live_pages) bad++;
    return bad;
}

static uint32_t test_check_arenas(void) {
    uint32_t bad = 0;
    for (uint32_t a = 0; a < next_arena; a++) {
        const Arena *ar = &arenas[a];
        if (ar->live_pages != test_arena_pages[a]) bad++;
        uint32_t cap = ar->avail_heap ? (1U << ar->heap_lg) : 0U;
        if (ar->slabs != test_arena_slabs[a] || ar->slabs > cap) bad++;
        for (uint32_t i = 0; i < ar->avail_len; i++) {
            const PageMeta *pm = &page_metas[ar->avail_heap[i]];
            if (pm->heap_pos != i || pm->arena_id != a || pm->kind != KIND_SLAB_HEAD || !pm->free_count) bad++;
            if (i && ar->avail_heap[(i - 1U) / 2U] > ar->avail_heap[i]) bad++;
        }
    }
    return bad;
}

static uint32_t test_check_commit(void) {
    uint32_t bad = 0;
    uint64_t chunks = 0;
    for (uint32_t w = 0; w < COMMIT_BM_WORDS; w++) {
        if (small_commit_bm[w] & ~commit_bm[w]) bad++;
        chunks += test_bits(small_commit_bm[w]);
    }
    if (chunks * COMMIT_CHUNK_BYTES > pool_4k_commit_bytes) bad++;
    return bad;
}

// Returns the number of broken invariants, other threads must be idle
FA_EXPORT uint32_t __cdecl fa_test_check_heap(void) {
    fa_lock_all();
    uint32_t bad = test_check_pages();
    bad += test_check_arenas();
    bad += test_check_commit();
    fa_unlock_all();
    return bad;
}

FA_EXPORT int __cdecl fa_test_self_unwind(uint64_t img_base, const void *rf,
                                          int *out_use_bp, int64_t *out_bytes) {
    return fa_parse_self_unwind_info((DWORD64)img_base, (const RUNTIME_FUNCTION *)rf,
                                     out_use_bp, out_bytes);
}

#include "fa_test_cb.c"
#include "fa_test_opts.c"

// Query requested modes separately from active hooks on a non-game PE.
FA_EXPORT int __cdecl fa_test_preset(int expected) {
    int all = (expected == 1 || expected == 3 || expected == 4 || expected == 6);
    int rel = (expected == 4 || expected == 5 || expected == 6);
    int enabled = (expected == 1 || expected == 2 || expected == 4 || expected == 6);
    int cb = (expected == 2) ? 3 : (enabled ? fa_default_cb_mode() : 0);
    int cbsk = (expected == 6) ? 3 : (rel ? 1 : (enabled ? 3 : 0));
    int eols = (expected == 6) ? 0 : (rel ? 7 : 0);
    return cfg_all_opt == all && cfg_relaxed == rel &&
           cfg_cb_opt == cb && cfg_cb_skip == cbsk && cfg_cb_prep == (enabled && cbsk == 3) &&
           cfg_en_lazy == enabled * 3 && cfg_en_lazy_min == 64 &&
           cfg_eol_pred == enabled && cfg_radar_queue == enabled &&
           cfg_craft_flow == enabled && cfg_craft_step == enabled && cfg_craft_items == enabled &&
           cfg_orbit_slots == enabled && cfg_hub_counts == enabled && cfg_ac_spawn == enabled &&
           cfg_ins_stacks == enabled && cfg_tl_schedule == enabled &&
           cfg_repack == enabled * 2 && cfg_pack_21 == enabled * 3 &&
           !en_lazy_active && !eol_pred_active && !rq_cache && !craft_flow_active &&
           !craft_step_active && !craft_items_active && !orbit_active && !hub_counts_active &&
           !ac_spawn_active && !ins_stacks_active && !tl_schedule_active && !repack_active &&
           cfg_en_opt == enabled && cfg_en_sparse == enabled && cfg_en_window == enabled &&
           cfg_eol_opt == enabled * 2 && cfg_eol_win == enabled * 4 &&
           cfg_eol_sort == eols && cfg_eol_sort_period == 64 &&
           cfg_radar_opt == enabled && cfg_radar_scan == enabled * 4 &&
           cfg_chart_batch == enabled && cfg_ac_blend == enabled * 2 && cfg_ac_nurbs == enabled &&
           !cb_detour_active && !en_detour_active && !en_sparse_active && !en_window_par_active &&
           !eol_opt_count && !eol_sort_active && !radar_opt_active && !radar_scan_active &&
           !fa_2128 && !cb_skip_active && !eol_win_active &&
           !chart_batch_active && !ac_blend_active && !ac_nurbs_active;
}
