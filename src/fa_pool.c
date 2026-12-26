// ============================================================================
// Pool Pages, Lazy Commit, Slab Heaps, TLS Caches & OS Fallback
// ============================================================================

FA_INLINE void page_bm_clear_free(uint32_t p) {
    uint32_t w = p >> 6;
    uint32_t b = p & 63U;
    uint64_t nw = (page_bm_l2[w] &= ~(1ULL << b));
    if (nw == 0) {
        page_bm_l1[w >> 6] &= ~(1ULL << (w & 63U));
    }
}

static void page_bm_set_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        page_bm_l2[w] |= mask;
        page_bm_l1[w >> 6] |= (1ULL << (w & 63U));
        p += take;
    }
}

static void page_bm_clear_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        uint64_t nw = (page_bm_l2[w] &= ~mask);
        if (nw == 0) {
            page_bm_l1[w >> 6] &= ~(1ULL << (w & 63U));
        }
        p += take;
    }
}

static void commit_bm_set_range(uint32_t c_start, uint32_t c_cnt) {
    uint32_t c = c_start;
    uint32_t end = c_start + c_cnt;
    while (c < end) {
        uint32_t w = c >> 6;
        uint32_t b = c & 63U;
        uint32_t take = 64U - b;
        if (take > end - c) take = end - c;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        uint64_t cur = fa_atomic_load_u64(&commit_bm[w]);
        fa_atomic_store_u64(&commit_bm[w], cur | mask);
        c += take;
    }
}

// ABI-exact Win10 1803+/1903+ VirtualAlloc2 extended parameter structs (SDK-independent)
typedef struct {
    PVOID  LowestStartingAddress;
    PVOID  HighestEndingAddress;
    SIZE_T Alignment;
} FA_MEM_ADDRESS_REQUIREMENTS;

typedef struct {
    uint64_t TypeAndReserved; // bits [7:0] = Type, [63:8] = 0
    union {
        uint64_t ULong64;
        PVOID    Pointer;
    };
} FA_MEM_EXTENDED_PARAMETER;
FA_STATIC_ASSERT(sizeof(FA_MEM_ADDRESS_REQUIREMENTS) == 24, mem_addr_req_24b);
FA_STATIC_ASSERT(sizeof(FA_MEM_EXTENDED_PARAMETER)   == 16, mem_ext_param_16b);

#define FA_MEM_EXT_PARAM_ADDR_REQ    1ULL
#define FA_MEM_EXT_PARAM_ATTR_FLAGS  5ULL
#define FA_MEM_NONPAGED_LARGE        0x00000008ULL
#define FA_MEM_NONPAGED_HUGE         0x00000010ULL

FA_INLINE int sub_is_quarantined(uint32_t sub_idx) {
    uint64_t w = fa_atomic_load_u64(&sub_quarantine_bm[sub_idx >> 6]);
    return (int)((w >> (sub_idx & 63U)) & 1ULL);
}

FA_INLINE int page_is_quarantined(uint32_t p) {
    if (fa_atomic_load_i32(&slice_state[p >> 14]) == 3) return 1;
    return sub_is_quarantined(p >> 12);
}

static void sub_quarantine_set(uint32_t sub_idx) {
    uint32_t w = sub_idx >> 6;
    uint64_t bit = 1ULL << (sub_idx & 63U);
    fa_atomic_store_u64(&sub_quarantine_bm[w], fa_atomic_load_u64(&sub_quarantine_bm[w]) | bit);
}

static void sub_quarantine_clear_4(uint32_t first_sub) {
    for (uint32_t k = 0; k < 4U; k++) {
        uint32_t sub_idx = first_sub + k;
        uint32_t w = sub_idx >> 6;
        uint64_t bit = 1ULL << (sub_idx & 63U);
        fa_atomic_store_u64(&sub_quarantine_bm[w], fa_atomic_load_u64(&sub_quarantine_bm[w]) & ~bit);
    }
}

// Must be called with pool_lock held
static void fence_quarantined_pages_locked(void) {
    uint32_t max_s = (pool_total_pages + (1U << 14) - 1U) >> 14;
    for (uint32_t s = 0; s < max_s; s++) {
        uint64_t sbit = 1ULL << (s & 63U);
        if ((slice_fenced_bm[s >> 6] & sbit) == 0 &&
            fa_atomic_load_i32(&slice_state[s]) == 3) {
            uint32_t sb = s << 14;
            uint32_t se = sb + (1U << 14);
            if (se > pool_total_pages) se = pool_total_pages;
            if (se > sb) page_bm_clear_range(sb, se - sb);
            slice_fenced_bm[s >> 6] |= sbit;
        }
    }
    uint32_t max_sub = (pool_total_pages + (1U << 12) - 1U) >> 12;
    for (uint32_t sub = 0; sub < max_sub; sub++) {
        uint64_t bit = 1ULL << (sub & 63U);
        if ((sub_fenced_bm[sub >> 6] & bit) == 0 && sub_is_quarantined(sub)) {
            uint32_t sb = sub << 12;
            uint32_t se = sb + (1U << 12);
            if (se > pool_total_pages) se = pool_total_pages;
            if (se > sb) page_bm_clear_range(sb, se - sb);
            sub_fenced_bm[sub >> 6] |= bit;
        }
    }
}

// Materializes a 1 GiB (or final tail) placeholder slice at [slice_off, slice_off + slice_sz).
// Returns:  1 = materialized (possibly with quarantined 256 MiB sub-slices),
//           0 = carved slice failed (quarantine this slice),
//          -1 = failed to split placeholder (quarantine remaining slices).
static int materialize_placeholder_slice(uint8_t *base, size_t total_sz, size_t slice_off, size_t slice_sz) {
    uint8_t *cur = base + slice_off;
    if (slice_off + slice_sz < total_sz) {
        if (!VirtualFree(cur, slice_sz, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            return -1;
        }
    }

    int tried_huge = 0;
    size_t used_large = (size_t)fa_atomic_load_u64(&pool_huge_1g_bytes) +
                        (size_t)fa_atomic_load_u64(&pool_large_2m_bytes);
    if (!pool_huge_1g_failed && slice_sz == (1ULL << 30) && used_large + slice_sz <= pool_large_budget) {
        tried_huge = 1;
        FA_MEM_EXTENDED_PARAMETER ext_huge;
        ext_huge.TypeAndReserved = FA_MEM_EXT_PARAM_ATTR_FLAGS;
        ext_huge.ULong64         = FA_MEM_NONPAGED_HUGE;
        void *v = TEST_FAIL_HUGE ? NULL : pVirtualAlloc2(
            NULL, cur, slice_sz,
            MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
            PAGE_READWRITE, &ext_huge, 1);
        if (v) {
            uint32_t c_start = (uint32_t)(slice_off >> COMMIT_CHUNK_SHIFT);
            uint32_t c_cnt   = (uint32_t)(slice_sz >> COMMIT_CHUNK_SHIFT);
            commit_bm_set_range(c_start, c_cnt);
            fa_atomic_fetch_add_u64(&pool_huge_1g_bytes, slice_sz);
            fa_atomic_fetch_add_u64(&pool_large_bytes, slice_sz);
            fa_atomic_store_i32(&pool_has_large_pages, 1);
            return 1;
        }
        pool_huge_1g_failed = 1;
    }

    if (!pool_large_2m_failed && used_large + slice_sz <= pool_large_budget) {
        tried_huge = 1;
        void *v = TEST_FAIL_HUGE ? NULL : pVirtualAlloc2(
            NULL, cur, slice_sz,
            MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
            PAGE_READWRITE, NULL, 0);
        if (v) {
            uint32_t c_start = (uint32_t)(slice_off >> COMMIT_CHUNK_SHIFT);
            uint32_t c_cnt   = (uint32_t)(slice_sz >> COMMIT_CHUNK_SHIFT);
            commit_bm_set_range(c_start, c_cnt);
            fa_atomic_fetch_add_u64(&pool_large_2m_bytes, slice_sz);
            fa_atomic_fetch_add_u64(&pool_large_bytes, slice_sz);
            fa_atomic_store_i32(&pool_has_large_pages, 1);
            return 1;
        }
        // Fallback: split 1 GiB slice into 4 x 256 MiB sub-placeholders for 2 MiB large pages
        if (slice_sz == (1ULL << 30)) {
            const size_t sub_sz = 256ULL << 20;
            uint32_t first_sub = (uint32_t)(slice_off >> 28);
            uint32_t ok_subs = 0;
            int split_k0_failed = 0;
            for (size_t k = 0; k < 4; k++) {
                size_t sub_off = slice_off + k * sub_sz;
                uint8_t *sub = base + sub_off;
                if (k < 3) {
                    if (!VirtualFree(sub, sub_sz, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                        pool_large_2m_failed = 1;
                        if (k == 0) {
                            split_k0_failed = 1;
                            break;
                        }
                        size_t rem_sz = (4U - k) * sub_sz;
                        void *rv = (TEST_FAIL_RESTORE && tried_huge) ? NULL : pVirtualAlloc2(
                            NULL, sub, rem_sz, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
                        if (rv) {
                            ok_subs += (uint32_t)(4U - k);
                        } else {
                            for (size_t qk = k; qk < 4; qk++) {
                                sub_quarantine_set(first_sub + (uint32_t)qk);
                            }
                        }
                        break;
                    }
                }
                size_t cur_used = (size_t)fa_atomic_load_u64(&pool_huge_1g_bytes) +
                                  (size_t)fa_atomic_load_u64(&pool_large_2m_bytes);
                if (!pool_large_2m_failed && cur_used + sub_sz <= pool_large_budget) {
                    tried_huge = 1;
                    void *sv = TEST_FAIL_HUGE ? NULL : pVirtualAlloc2(
                        NULL, sub, sub_sz,
                        MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, NULL, 0);
                    if (sv) {
                        uint32_t c_start = (uint32_t)(sub_off >> COMMIT_CHUNK_SHIFT);
                        uint32_t c_cnt   = (uint32_t)(sub_sz >> COMMIT_CHUNK_SHIFT);
                        commit_bm_set_range(c_start, c_cnt);
                        fa_atomic_fetch_add_u64(&pool_large_2m_bytes, sub_sz);
                        fa_atomic_fetch_add_u64(&pool_large_bytes, sub_sz);
                        fa_atomic_store_i32(&pool_has_large_pages, 1);
                        ok_subs++;
                        continue;
                    }
                    pool_large_2m_failed = 1;
                }
                void *rv = (TEST_FAIL_RESTORE && tried_huge) ? NULL : pVirtualAlloc2(
                    NULL, sub, sub_sz, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
                if (rv) {
                    ok_subs++;
                } else {
                    sub_quarantine_set(first_sub + (uint32_t)k);
                }
            }
            if (!split_k0_failed) {
                if (ok_subs == 0) {
                    sub_quarantine_clear_4(first_sub);
                    return 0;
                }
                return 1;
            }
        }
        pool_large_2m_failed = 1;
    }

    void *rv = (TEST_FAIL_RESTORE && tried_huge) ? NULL : pVirtualAlloc2(
        NULL, cur, slice_sz,
        MEM_RESERVE | MEM_REPLACE_PLACEHOLDER,
        PAGE_READWRITE, NULL, 0);
    return (rv != NULL) ? 1 : 0;
}

// Must be called with huge_lock held
static void materialize_placeholders_up_to(uint8_t *base, size_t psz, size_t end_byte) {
    while (pool_placeholder_off < end_byte && pool_placeholder_off < psz) {
        size_t slice_off = pool_placeholder_off;
        size_t slice_sz = 1ULL << 30;
        if (slice_off + slice_sz > psz) {
            slice_sz = psz - slice_off;
        }
        uint32_t s = (uint32_t)(slice_off >> 30);
        int rc = materialize_placeholder_slice(base, psz, slice_off, slice_sz);
        if (rc == 1) {
            fa_atomic_store_i32(&slice_state[s], 2);
            pool_placeholder_off += slice_sz;
        } else if (rc == 0) {
            fa_atomic_store_i32(&slice_state[s], 3);
            pool_placeholder_off += slice_sz;
        } else {
            uint32_t max_s = (uint32_t)((psz + (1ULL << 30) - 1ULL) >> 30);
            for (uint32_t qs = s; qs < max_s; qs++) {
                fa_atomic_store_i32(&slice_state[qs], 3);
            }
            pool_placeholder_off = psz;
            break;
        }
    }
}

// Ensures [p .. p + npages - 1] are backed and committed outside pool_lock so other
// threads never stall on pool_lock while the kernel zeroes a 1 GiB / 2 MiB slice.
static int ensure_pages_committed(uint32_t p, uint32_t npages) {
    uint32_t s0   = p >> 14;
    uint32_t s1   = (p + npages - 1U) >> 14;
    uint32_t sub0 = p >> 12;
    uint32_t sub1 = (p + npages - 1U) >> 12;
    uint32_t c_start = p >> COMMIT_PAGES_SHIFT;
    uint32_t c_end   = (p + npages - 1U) >> COMMIT_PAGES_SHIFT;

    int fast_ok = 1;
    for (uint32_t s = s0; s <= s1; s++) {
        int32_t st = fa_atomic_load_i32(&slice_state[s]);
        if (st == 3) return 0;
        if (st != 2) { fast_ok = 0; break; }
    }
    if (fast_ok) {
        for (uint32_t sub = sub0; sub <= sub1; sub++) {
            if (sub_is_quarantined(sub)) return 0;
        }
        for (uint32_t c = c_start; c <= c_end; c++) {
            uint64_t w = fa_atomic_load_u64(&commit_bm[c >> 6]);
            if (FA_UNLIKELY(((w >> (c & 63U)) & 1ULL) == 0)) {
                fast_ok = 0;
                break;
            }
        }
        if (fast_ok) return 1;
    }

    DWORD saved_err = GetLastError();
    if (!fa_lock(&huge_lock)) return 0;
    if (pool_uses_placeholders) {
        size_t psz = (size_t)fa_atomic_load_u64(&pool_size);
        materialize_placeholders_up_to(pool_base, psz, (size_t)(p + npages) << PAGE_SHIFT);
    }
    for (uint32_t s = s0; s <= s1; s++) {
        if (fa_atomic_load_i32(&slice_state[s]) == 3) {
            fa_unlock(&huge_lock);
            SetLastError(saved_err);
            return 0;
        }
    }
    for (uint32_t sub = sub0; sub <= sub1; sub++) {
        if (sub_is_quarantined(sub)) {
            fa_unlock(&huge_lock);
            SetLastError(saved_err);
            return 0;
        }
    }
    size_t psz = (size_t)fa_atomic_load_u64(&pool_size);
    for (uint32_t c = c_start; c <= c_end; c++) {
        uint32_t cw = c >> 6;
        uint64_t cb = 1ULL << (c & 63U);
        uint64_t w = fa_atomic_load_u64(&commit_bm[cw]);
        if (FA_UNLIKELY((w & cb) == 0)) {
            uint8_t *addr = pool_base + ((size_t)c << COMMIT_CHUNK_SHIFT);
            size_t   rem  = psz - ((size_t)c << COMMIT_CHUNK_SHIFT);
            size_t   csz  = (rem < COMMIT_CHUNK_BYTES) ? rem : COMMIT_CHUNK_BYTES;
            if (!VirtualAlloc(addr, csz, MEM_COMMIT, PAGE_READWRITE)) {
                fa_unlock(&huge_lock);
                SetLastError(saved_err);
                return 0;
            }
            fa_atomic_store_u64(&commit_bm[cw], w | cb);
            if (csz == COMMIT_CHUNK_BYTES) small_commit_bm[cw] |= cb;
            fa_atomic_fetch_add_u64(&pool_4k_commit_bytes, csz);
        }
    }
    fa_unlock(&huge_lock);
    SetLastError(saved_err);
    return 1;
}

static int32_t pool_alloc_pages(uint32_t npages, int *is_fresh) {
    if (npages == 0 || npages > pool_total_pages) return -1;

retry_alloc:;
    uint32_t alloc_p = 0;
    int fresh = 0;

    if (!fa_lock(&pool_lock)) return -1;

    if (npages == 1U) {
        uint32_t l1_cnt = (pool_total_pages + 4095U) >> 12;
        for (uint32_t g = 0; g < l1_cnt; g++) {
            uint64_t l1 = page_bm_l1[g];
            if (!l1) continue;
            uint32_t w = (g << 6) + fa_ctz64(l1);
            uint32_t b = fa_ctz64(page_bm_l2[w]);
            uint32_t p = (w << 6) + b;
            if (p >= pool_total_pages) break;
            uint32_t prev_hw = pool_high_water;
            page_bm_clear_free(p);
            if (p + 1U > prev_hw) fa_atomic_store_u32(&pool_high_water, p + 1U);
            uint32_t lp = pool_live_pages + 1U;
            fa_atomic_store_u32(&pool_live_pages, lp);
            if (lp > pool_peak_pages) fa_atomic_store_u32(&pool_peak_pages, lp);
            if (lp > pool_trim_peak) pool_trim_peak = lp;
            alloc_p = p;
            fresh = (p >= prev_hw);
            fa_unlock(&pool_lock);
            goto got_pages;
        }
        fa_unlock(&pool_lock);
        return -1;
    }

    uint32_t limit = pool_total_pages;
    uint32_t p = 0;
    while (p <= limit - npages) {
        uint32_t g = p >> 12;
        if (page_bm_l1[g] == 0) {
            p = (g + 1U) << 12;
            continue;
        }
        uint32_t w = p >> 6;
        uint64_t word = page_bm_l2[w] >> (p & 63U);
        if (word == 0) {
            p = (w + 1U) << 6;
            continue;
        }
        p += fa_ctz64(word);
        if (p > limit - npages) break;

        uint32_t rem = npages;
        uint32_t cur = p;
        int ok = 1;
        while (rem > 0) {
            uint32_t cw = cur >> 6;
            uint32_t cb = cur & 63U;
            uint32_t need = 64U - cb;
            if (need > rem) need = rem;
            uint64_t shifted = page_bm_l2[cw] >> cb;
            uint64_t mask = (need == 64U) ? ~0ULL : ((1ULL << need) - 1ULL);
            if ((shifted & mask) != mask) {
                uint32_t fail_off = fa_ctz64(~shifted);
                p = cur + fail_off + 1U;
                ok = 0;
                break;
            }
            cur += need;
            rem -= need;
        }
        if (ok) {
            uint32_t prev_hw = pool_high_water;
            page_bm_clear_range(p, npages);
            if (p + npages > prev_hw) fa_atomic_store_u32(&pool_high_water, p + npages);
            uint32_t lp = pool_live_pages + npages;
            fa_atomic_store_u32(&pool_live_pages, lp);
            if (lp > pool_peak_pages) fa_atomic_store_u32(&pool_peak_pages, lp);
            if (lp > pool_trim_peak) pool_trim_peak = lp;
            alloc_p = p;
            fresh = (p >= prev_hw);
            fa_unlock(&pool_lock);
            goto got_pages;
        }
    }

    fa_unlock(&pool_lock);
    return -1;

got_pages:
    if (FA_UNLIKELY(!ensure_pages_committed(alloc_p, npages))) {
        uint32_t end = alloc_p + npages;
        int hit_quarantine = 0;
        fa_lock(&pool_lock);
        // Pages of a lost slice stay taken, another thread can have fenced it already
        for (uint32_t q = alloc_p, next; q < end; q = next) {
            next = ((q >> 12) + 1U) << 12;
            if (next > end) next = end;
            if (page_is_quarantined(q)) hit_quarantine = 1;
            else page_bm_set_range(q, next - q);
        }
        fence_quarantined_pages_locked();
        if (pool_live_pages >= npages) fa_atomic_store_u32(&pool_live_pages, pool_live_pages - npages);
        fa_unlock(&pool_lock);
        if (hit_quarantine) goto retry_alloc;
        return -1;
    }
    if (is_fresh) *is_fresh = fresh;
    return (int32_t)alloc_p;
}

// Gives idle 2 MiB chunks back to Windows. Large pages stay, they cannot be decommitted.
static void pool_trim(void) {
    DWORD saved_err = GetLastError();
    uint32_t c = 0;
    int more = 1;
    while (more && fa_lock(&huge_lock)) {
        if (!fa_lock(&pool_lock)) {
            fa_unlock(&huge_lock);
            break;
        }
        uint32_t end = (pool_high_water + 31U) >> 5;
        for (uint32_t left = TRIM_WINDOW_CHUNKS; c < end && left > 0; c++) {
            uint64_t bit = 1ULL << (c & 63U);
            if ((small_commit_bm[c >> 6] & bit) == 0) continue;
            if ((uint32_t)(page_bm_l2[c >> 1] >> ((c & 1U) << 5)) != 0xFFFFFFFFU) continue;
            left--;
            if (!VirtualFree(pool_base + ((size_t)c << COMMIT_CHUNK_SHIFT), COMMIT_CHUNK_BYTES, MEM_DECOMMIT)) continue;
            small_commit_bm[c >> 6] &= ~bit;
            fa_atomic_store_u64(&commit_bm[c >> 6], fa_atomic_load_u64(&commit_bm[c >> 6]) & ~bit);
            fa_atomic_fetch_add_u64(&pool_4k_commit_bytes, 0ULL - COMMIT_CHUNK_BYTES);
        }
        more = (c < end);
        fa_unlock(&pool_lock);
        fa_unlock(&huge_lock);
    }
    SetLastError(saved_err);
}

// Must be called with pool_lock held. Returns 1 when idle pages should go back to Windows.
// That is after half of the live pages were freed, and again after every further eighth
// until the number of live pages grows.
FA_INLINE int pool_drop_live(uint32_t npages) {
    if (pool_live_pages >= npages) fa_atomic_store_u32(&pool_live_pages, pool_live_pages - npages);
    uint32_t live = pool_live_pages, peak = pool_trim_peak;
    if (!cfg_trim || peak - live < TRIM_STEP_PAGES) return 0;
    int falling = (pool_trim_last != 0 && peak < pool_trim_last + TRIM_STEP_PAGES);
    if (falling ? peak - live < peak / 8U : (live > peak / 2U || peak - live < TRIM_MIN_PAGES)) return 0;
    pool_trim_peak = live;
    pool_trim_last = live + 1U;
    return 1;
}

static void pool_free_pages(uint32_t start_page, uint32_t npages) {
    if (!fa_lock(&pool_lock)) return;
    for (uint32_t k = 0; k < npages; k++) {
        fa_atomic_store_u8(&page_metas[start_page + k].kind, KIND_FREE);
    }
    page_bm_set_range(start_page, npages);
    int trim = pool_drop_live(npages);
    fa_unlock(&pool_lock);
    if (FA_UNLIKELY(trim)) pool_trim();
}

static void pool_free_large(uint32_t head) {
    if (!fa_lock(&pool_lock)) return;
    PageMeta *pm = &page_metas[head];
    if (FA_UNLIKELY(pm->kind != KIND_LARGE_HEAD)) {
        fa_unlock(&pool_lock);
        abort();
    }
    uint32_t npages = pm->free_count;
    for (uint32_t k = 0; k < npages; k++) {
        fa_atomic_store_u8(&page_metas[head + k].kind, KIND_FREE);
    }
    page_bm_set_range(head, npages);
    int trim = pool_drop_live(npages);
    fa_unlock(&pool_lock);
    if (FA_UNLIKELY(trim)) pool_trim();
}

// Returns the unused tail pages of a large span to the pool, and its new usable size
static size_t pool_shrink_large(uint32_t head, size_t size) {
    PageMeta *pm = &page_metas[head];
    uint32_t keep = (uint32_t)((pm->base_bias + size + PAGE_SIZE_FA - 1ULL) >> PAGE_SHIFT);
    if (keep == 0) keep = 1U;
    if (keep < pm->free_count && fa_lock(&pool_lock)) {
        uint32_t drop = pm->free_count - keep;
        for (uint32_t k = 0; k < drop; k++) {
            fa_atomic_store_u8(&page_metas[head + keep + k].kind, KIND_FREE);
        }
        pm->free_count = keep;
        page_bm_set_range(head + keep, drop);
        int trim = pool_drop_live(drop);
        fa_unlock(&pool_lock);
        if (FA_UNLIKELY(trim)) pool_trim();
    }
    return ((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias;
}

// ============================================================================
// Exact Per-Arena Binary Min-Heap of Partially-Free Slabs
// ============================================================================
FA_INLINE int arena_heap_push(Arena *a, uint32_t pidx) {
    if (a->avail_len >= a->avail_cap) {
        uint32_t old_cap = a->avail_cap;
        uint32_t *old_heap = a->avail_heap;
        uint32_t ncap = (old_cap == 0) ? 16U : (old_cap << 1);
        size_t got_bytes = 0;
        uint32_t *nh = (uint32_t *)meta_alloc((size_t)ncap * sizeof(uint32_t), &got_bytes);
        if (!nh) return 0;
        if (a->avail_len > 0) {
            memcpy(nh, old_heap, (size_t)a->avail_len * sizeof(uint32_t));
        }
        a->avail_heap = nh;
        a->avail_cap = (uint32_t)(got_bytes / sizeof(uint32_t));
        if (old_heap) {
            meta_free(old_heap, (size_t)old_cap * sizeof(uint32_t));
        }
    }
    uint32_t i = a->avail_len++;
    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= pidx) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    a->avail_heap[i] = pidx;
    page_metas[pidx].heap_pos = i;
    return 1;
}

FA_INLINE void arena_heap_remove(Arena *a, uint32_t pidx) {
    uint32_t i = page_metas[pidx].heap_pos;
    if (i >= a->avail_len) return;
    page_metas[pidx].heap_pos = 0xFFFFFFFFU;
    uint32_t last = a->avail_heap[--a->avail_len];
    if (i == a->avail_len) return;

    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= last) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    for (;;) {
        uint32_t l = (i << 1) + 1U;
        if (l >= a->avail_len) break;
        uint32_t r = l + 1U;
        uint32_t c = (r < a->avail_len && a->avail_heap[r] < a->avail_heap[l]) ? r : l;
        uint32_t cp = a->avail_heap[c];
        if (last <= cp) break;
        a->avail_heap[i] = cp;
        page_metas[cp].heap_pos = i;
        i = c;
    }
    a->avail_heap[i] = last;
    page_metas[last].heap_pos = i;
}

// ============================================================================
// Windows Large-Page Privilege & Unified 128 GiB Virtual Pool Setup
// ============================================================================
// Uses ntdll!RtlAdjustPrivilege with the well-known [MS-LSAD] LUID 4
// (SE_LOCK_MEMORY_PRIVILEGE): avoids advapi32.dll dependency and avoids
// LookupPrivilegeValueA's RPC call to lsass.exe inside DllMain loader lock.
typedef LONG (WINAPI *PFN_RtlAdjustPrivilege)(ULONG, BOOLEAN, BOOLEAN, PBOOLEAN);
#define FA_SE_LOCK_MEMORY_PRIVILEGE 4UL

static int enable_lock_memory_privilege(void) {
    HMODULE hnt = GetModuleHandleA("ntdll.dll");
    if (!hnt) return 0;
    PFN_RtlAdjustPrivilege pRtlAdjustPrivilege =
        (PFN_RtlAdjustPrivilege)(uintptr_t)GetProcAddress(hnt, "RtlAdjustPrivilege");
    if (!pRtlAdjustPrivilege) return 0;
    BOOLEAN was_enabled = FALSE;
    LONG st = pRtlAdjustPrivilege(FA_SE_LOCK_MEMORY_PRIVILEGE, TRUE, FALSE, &was_enabled);
    return (st == 0) ? 1 : 0; // STATUS_SUCCESS == 0
}

static size_t auto_target_large_bytes(void) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return 4ULL << 30;
    size_t avail = (size_t)ms.ullAvailPhys;
    size_t total = (size_t)ms.ullTotalPhys;
    // Leave at least 4 GiB headroom for Windows + GPU + drivers
    size_t budget = (avail > (4ULL << 30)) ? (avail - (4ULL << 30)) : 0ULL;
    size_t cap60  = (total / 10ULL) * 6ULL;
    if (budget > cap60) budget = cap60;
    if (budget > (16ULL << 30)) budget = 16ULL << 30;
    // Round down to 1 GiB boundary
    return budget & ~((1ULL << 30) - 1ULL);
}

static void init_arena(uint16_t aid, uint8_t bclass, uint32_t slot_size,
                       uintptr_t pc, uint8_t is_nursery) {
    Arena *a = &arenas[aid];
    a->lock           = 0;
    a->slot_size      = slot_size;
    a->magic_mul      = ((1ULL << 40) + slot_size - 1ULL) / slot_size;
    a->avail_heap     = NULL;
    a->avail_len      = 0;
    a->avail_cap      = 0;
    a->live_pages     = 0;
    a->peak_pages     = 0;
    a->cur_pidx       = 0xFFFFFFFFU;
    a->cur_slot       = 0;
    a->caller_pc      = pc;
    a->color_seq      = (uint16_t)(aid * 17U);
    a->slabs_minted   = 0;
    a->base_class     = bclass;
    a->min_slab_pages = (slot_size <= 1024U) ? 1U : (uint8_t)MED_SLAB_PAGES;
    a->is_nursery     = is_nursery;
    a->no_color       = 0;
}

static WtlsCache *wtls_alloc_cache(void) {
    if (!fa_lock(&meta_lock)) return NULL;
    WtlsCache *c = wtls_free_list;
    if (c) {
        wtls_free_list = c->next_free;
        fa_unlock(&meta_lock);
        c->next_free = NULL;
        return c;
    }
    size_t csz = (sizeof(WtlsCache) + 63ULL) & ~63ULL;
    if (meta_lp_pool && meta_lp_bump + csz <= META_LP_BYTES) {
        c = (WtlsCache *)(meta_lp_pool + meta_lp_bump);
        fa_atomic_store_u64(&meta_lp_bump, meta_lp_bump + csz);
        fa_unlock(&meta_lock);
        memset(c, 0, sizeof(WtlsCache));
        return c;
    }
    if (meta_pool && meta_bump + csz <= META_POOL_BYTES) {
        if (meta_bump + csz > meta_committed) {
            size_t need = ((meta_bump + csz) + (2ULL << 20) - 1ULL) & ~((2ULL << 20) - 1ULL);
            if (need > META_POOL_BYTES) need = META_POOL_BYTES;
            DWORD saved_err = GetLastError();
            void *cp = VirtualAlloc(meta_pool + meta_committed, need - meta_committed, MEM_COMMIT, PAGE_READWRITE);
            SetLastError(saved_err);
            if (!cp) {
                fa_unlock(&meta_lock);
                return NULL;
            }
            meta_committed = need;
        }
        c = (WtlsCache *)(meta_pool + meta_bump);
        fa_atomic_store_u64(&meta_bump, meta_bump + csz);
        fa_unlock(&meta_lock);
        memset(c, 0, sizeof(WtlsCache));
        return c;
    }
    fa_unlock(&meta_lock);
    DWORD saved_err = GetLastError();
    c = (WtlsCache *)VirtualAlloc(NULL, csz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (c) SetLastError(saved_err);
    return c;
}

static void wtls_return_cache(WtlsCache *c) {
    if (!c || !fa_lock(&meta_lock)) return;
    c->next_free = wtls_free_list;
    wtls_free_list = c;
    fa_unlock(&meta_lock);
}

static void wtls_flush_thread(WtlsCache *c) {
    if (!c || c == WTLS_EXITED) return;
    tls_wtls_ptr = WTLS_EXITED;
    uintptr_t pbase = (uintptr_t)pool_base;
    for (int i = 0; i < WTLS_BUCKETS; i++) {
        uint16_t cnt = c->b[i].count;
        c->b[i].count = 0;
        for (uint16_t j = 0; j < cnt; j++) {
            void *p = c->b[i].ptrs[j];
            uintptr_t off = (uintptr_t)p - pbase;
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            uint32_t head = page_metas[pidx].head_page;
            arena_free_direct(off, pidx, head, &page_metas[head]);
        }
    }
    wtls_return_cache(c);
}

static WtlsCache *wtls_get_or_init(void) {
    WtlsCache *c = tls_wtls_ptr;
    if (FA_LIKELY((uintptr_t)c > 1ULL)) return c;
    if (c == WTLS_EXITED) return NULL;
    c = wtls_alloc_cache();
    if (!c) return NULL;
    tls_wtls_ptr = c;
    return c;
}

static uint8_t *alloc_unified_pool(int target_proc, int has_lock_priv, size_t test_pool_bytes, size_t *out_mapped_sz) {
    *out_mapped_sz = 0;
    if (!target_proc) {
        if (test_pool_bytes > 0) {
            uint8_t *p = (uint8_t *)VirtualAlloc(NULL, test_pool_bytes, MEM_RESERVE, PAGE_READWRITE);
            if (p) *out_mapped_sz = test_pool_bytes;
            return p;
        }
        static const size_t try_non_target[] = { 4ULL << 30, 1ULL << 30, 256ULL << 20, 64ULL << 20 };
        for (size_t i = 0; i < sizeof(try_non_target) / sizeof(try_non_target[0]); i++) {
            uint8_t *p = (uint8_t *)VirtualAlloc(NULL, try_non_target[i], MEM_RESERVE, PAGE_READWRITE);
            if (p) {
                *out_mapped_sz = try_non_target[i];
                return p;
            }
        }
        return NULL;
    }

    size_t want_large = 0;
    SIZE_T lp_min = GetLargePageMinimum();

    if (cfg_pool_gb >= 0 && lp_min > 0 && has_lock_priv) {
        if (cfg_pool_gb > 0) {
            want_large = (size_t)cfg_pool_gb << 30;
            if (want_large > ((size_t)MAX_POOL_GB << 30)) want_large = (size_t)MAX_POOL_GB << 30;
        } else {
            want_large = auto_target_large_bytes();
        }
        want_large &= ~(lp_min - 1ULL);
    }

    // Path 1: Contiguous placeholder window (up to 128 GiB, aligned to 1 GiB) fronted by
    //         1 GiB Huge Pages (MEM_EXTENDED_PARAMETER_NONPAGED_HUGE), stepping down
    //         to 2 MiB Large Pages and lazy 4 KiB demand-commit overflow on demand.
    static const uint64_t try_gb[] = { MAX_POOL_GB, 64ULL, 32ULL, 16ULL, 8ULL, 4ULL, 1ULL };
    size_t ntry = test_pool_bytes ? 1 : (sizeof(try_gb) / sizeof(try_gb[0]));

    if (want_large > 0 && pVirtualAlloc2) {
        FA_MEM_ADDRESS_REQUIREMENTS req;
        req.LowestStartingAddress = NULL;
        req.HighestEndingAddress  = NULL;
        req.Alignment             = (lp_min < (1ULL << 30)) ? (1ULL << 30) : lp_min;

        FA_MEM_EXTENDED_PARAMETER ext;
        ext.TypeAndReserved = FA_MEM_EXT_PARAM_ADDR_REQ;
        ext.Pointer         = &req;

        for (size_t i = 0; i < ntry; i++) {
            size_t total_sz = test_pool_bytes ? test_pool_bytes : ((size_t)try_gb[i] << 30);
            uint8_t *base = (uint8_t *)pVirtualAlloc2(
                NULL, NULL, total_sz, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &ext, 1);
            if (!base && req.Alignment > lp_min) {
                req.Alignment = lp_min;
                base = (uint8_t *)pVirtualAlloc2(
                    NULL, NULL, total_sz, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &ext, 1);
            }
            if (base) {
                if (want_large > total_sz) want_large = total_sz & ~(lp_min - 1ULL);
                pool_large_budget      = want_large;
                pool_uses_placeholders = 1;
                pool_placeholder_off   = 0;
                *out_mapped_sz         = total_sz;
                return base;
            }
        }
    }

    // Path 2: Single contiguous VirtualAlloc(MEM_LARGE_PAGES) descending fallback (older Windows)
    if (want_large > 0 && !TEST_FAIL_HUGE) {
        size_t max_lp = test_pool_bytes ? test_pool_bytes : want_large;
        if (want_large < max_lp) max_lp = want_large;
        for (size_t sz = max_lp; sz >= (1ULL << 30); sz -= (512ULL << 20)) {
            sz &= ~(lp_min - 1ULL);
            uint8_t *p = (uint8_t *)VirtualAlloc(
                NULL, sz, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
            if (p) {
                uint32_t committed_chunks = (uint32_t)(sz >> COMMIT_CHUNK_SHIFT);
                commit_bm_set_range(0, committed_chunks);
                fa_atomic_store_u64(&pool_large_bytes, sz);
                fa_atomic_store_u64(&pool_large_2m_bytes, sz);
                fa_atomic_store_i32(&pool_has_large_pages, 1);
                *out_mapped_sz = sz;
                return p;
            }
            if (sz < (1536ULL << 20)) break;
        }
    }

    // Path 3: Pure demand-committed MEM_RESERVE fallback (descending up to 128 GiB)
    for (size_t i = 0; i < ntry; i++) {
        size_t total_sz = test_pool_bytes ? test_pool_bytes : ((size_t)try_gb[i] << 30);
        uint8_t *p = (uint8_t *)VirtualAlloc(NULL, total_sz, MEM_RESERVE, PAGE_READWRITE);
        if (p) {
            *out_mapped_sz = total_sz;
            return p;
        }
    }
    return NULL;
}

static PageMeta *alloc_page_metas(size_t mapped_sz, int has_lock_priv, size_t large_budget) {
    if (mapped_sz == 0) return NULL;
    size_t pm_bytes = (mapped_sz >> PAGE_SHIFT) * sizeof(PageMeta);
    if (pm_bytes < 4096ULL) pm_bytes = 4096ULL;
    SIZE_T lp_min = GetLargePageMinimum();

    if (has_lock_priv && lp_min > 0 && !TEST_FAIL_HUGE) {
        size_t budget_pm = (large_budget >> PAGE_SHIFT) * sizeof(PageMeta);
        size_t lp_front = (budget_pm > (16ULL << 20)) ? budget_pm : (16ULL << 20);
        lp_front = (lp_front + lp_min - 1ULL) & ~(lp_min - 1ULL);
        size_t pm_lp_round = (pm_bytes + lp_min - 1ULL) & ~(lp_min - 1ULL);
        if (lp_front >= pm_lp_round) {
            PageMeta *pm = (PageMeta *)VirtualAlloc(
                NULL, pm_lp_round, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
            if (pm) return pm;
        } else if (pVirtualAlloc2 && pm_bytes > lp_front) {
            size_t tail_bytes = ((pm_bytes - lp_front) + 4095ULL) & ~4095ULL;
            size_t total_pm = lp_front + tail_bytes;
            FA_MEM_ADDRESS_REQUIREMENTS req;
            req.LowestStartingAddress = NULL;
            req.HighestEndingAddress  = NULL;
            req.Alignment             = lp_min;
            FA_MEM_EXTENDED_PARAMETER ext;
            ext.TypeAndReserved = FA_MEM_EXT_PARAM_ADDR_REQ;
            ext.Pointer         = &req;
            uint8_t *base = (uint8_t *)pVirtualAlloc2(
                NULL, NULL, total_pm, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &ext, 1);
            if (base) {
                if (VirtualFree(base, lp_front, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                    void *p1 = pVirtualAlloc2(
                        NULL, base, lp_front,
                        MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, NULL, 0);
                    void *p2 = pVirtualAlloc2(
                        NULL, base + lp_front, tail_bytes,
                        MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, NULL, 0);
                    if (p1 && p2) return (PageMeta *)base;
                    VirtualFree(base, 0, MEM_RELEASE);
                    VirtualFree(base + lp_front, 0, MEM_RELEASE);
                } else {
                    VirtualFree(base, 0, MEM_RELEASE);
                }
            }
        }
    }
    return (PageMeta *)VirtualAlloc(NULL, pm_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

// ============================================================================
// OS Fallback & Large Multi-Page Span Allocators
// ============================================================================
static int os_table_ensure_cap(void) {
    if (os_table && (os_used + 1U) * 2U <= os_cap) return 1;
    uint32_t ncap;
    if (!os_table) {
        ncap = OS_INIT_CAP;
    } else if (os_count * 4U < os_cap) {
        ncap = os_cap; // purge tombstones without doubling
    } else {
        ncap = os_cap << 1;
        if (ncap <= os_cap) return 0;
    }
    size_t nbytes = (size_t)ncap * sizeof(OsAllocEntry);
    OsAllocEntry *nt = (OsAllocEntry *)VirtualAlloc(NULL, nbytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!nt) return os_table != NULL; // entries are left in the present table

    OsAllocEntry *old = os_table;
    if (old) {
        for (uint32_t i = 0; i < os_cap; i++) {
            void *up = old[i].user_ptr;
            if (up && up != OS_TOMBSTONE) {
                uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & (ncap - 1U));
                for (uint32_t j = 0; j < ncap; j++) {
                    uint32_t idx = (start + j) & (ncap - 1U);
                    if (!nt[idx].user_ptr) {
                        nt[idx] = old[i];
                        break;
                    }
                }
            }
        }
    }
    os_table = nt;
    os_cap   = ncap;
    os_used  = os_count;
    if (old) VirtualFree(old, 0, MEM_RELEASE);
    return 1;
}

// Called under os_lock
static OsAllocEntry *os_table_find(const void *up) {
    if (!os_table || os_count == 0) return NULL;
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        OsAllocEntry *e = &os_table[(start + i) & mask];
        if (!e->user_ptr) return NULL;
        if (e->user_ptr == up) return e;
    }
    return NULL;
}

static void os_filter_inc(uintptr_t addr) {
    uint32_t idx = (uint32_t)(hash64((uint64_t)addr) & 1023U);
    fa_atomic_store_u32(&os_filter[idx], fa_atomic_load_u32(&os_filter[idx]) + 1U);
}

static void os_filter_dec(uintptr_t addr) {
    uint32_t idx = (uint32_t)(hash64((uint64_t)addr) & 1023U);
    uint32_t cur = fa_atomic_load_u32(&os_filter[idx]);
    if (cur > 0U) fa_atomic_store_u32(&os_filter[idx], cur - 1U);
}

static uint32_t os_table_insert_locked(void *raw, void *up, size_t usable, OsSlab *slab) {
    if (!os_table_ensure_cap()) return UINT32_MAX;
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & mask);
    uint32_t first_tomb = UINT32_MAX;
    uint32_t dst = UINT32_MAX;
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) {
            dst = (first_tomb != UINT32_MAX) ? first_tomb : idx;
            break;
        }
        if (cur == OS_TOMBSTONE && first_tomb == UINT32_MAX) {
            first_tomb = idx;
        }
    }
    if (dst == UINT32_MAX) dst = first_tomb;
    if (dst == UINT32_MAX) return UINT32_MAX;
    if (os_table[dst].user_ptr == NULL) os_used++;
    os_table[dst].base     = raw;
    os_table[dst].user_ptr = up;
    os_table[dst].usable   = usable;
    os_table[dst].slab     = slab;
    fa_atomic_store_u32(&os_count, os_count + 1U);
    os_filter_inc((uintptr_t)up);
    return dst;
}

static void *os_fallback_alloc(size_t size, size_t align, int zero) {
    if (align < 4096ULL) align = 4096ULL;
    if (FA_UNLIKELY(size > (1ULL << 46) || align > (1ULL << 30))) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    DWORD saved_err = GetLastError();
    void *raw = NULL;
    size_t total = 0;
    if (align <= PAGE_SIZE_FA) {
        size_t direct_sz = (size + 4095ULL) & ~4095ULL;
        if (direct_sz == 0) direct_sz = 4096ULL;
        raw = VirtualAlloc(NULL, direct_sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (raw && (((uintptr_t)raw & (align - 1ULL)) == 0)) {
            total = direct_sz;
        } else if (raw) {
            VirtualFree(raw, 0, MEM_RELEASE);
            raw = NULL;
        }
    }
    if (!raw) {
        total = size + align;
        raw = VirtualAlloc(NULL, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    if (!raw) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    uintptr_t up = ((uintptr_t)raw + align - 1ULL) & ~(align - 1ULL);
    size_t usable = total - (up - (uintptr_t)raw);

    uint32_t dst = UINT32_MAX;
    if (fa_lock(&os_lock)) {
        dst = os_table_insert_locked(raw, (void *)up, usable, NULL);
        fa_unlock(&os_lock);
    }
    if (dst == UINT32_MAX) {
        VirtualFree(raw, 0, MEM_RELEASE);
        fa_set_errno(ENOMEM);
        return NULL;
    }
    SetLastError(saved_err);
    (void)zero; // fresh VirtualAlloc is guaranteed zero-filled by Windows
    return (void *)up;
}

FA_INLINE void os_slab_unlink(OsSlab *s) {
    OsSlab **head = &os_partial_bins[s->bin_idx];
    if (s->prev) s->prev->next = s->next;
    else *head = s->next;
    if (s->next) s->next->prev = s->prev;
    s->prev = NULL;
    s->next = NULL;
}

FA_INLINE void os_slab_link(OsSlab *s) {
    OsSlab **head = &os_partial_bins[s->bin_idx];
    s->prev = NULL;
    s->next = *head;
    if (*head) (*head)->prev = s;
    *head = s;
}

static void *os_arena_fallback_alloc(const Arena *a, size_t req_size, int zero) {
    uint32_t ssz = a->slot_size;
    size_t fb_align = (size_t)ssz & (0ULL - (size_t)ssz);
    if (fb_align < 16ULL) fb_align = 16ULL;

    uint16_t bin_idx;
    if (a->base_class != 0xFF && a->base_class < MAX_CLASSES) {
        bin_idx = a->base_class;
    } else {
        uint32_t ai = 0;
        while (ai < 8U && (128U << ai) < ssz) ai++;
        bin_idx = (uint16_t)(MAX_CLASSES + ai);
    }

    DWORD saved_err = GetLastError();
    if (!fa_lock(&os_lock)) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    OsSlab *s = os_partial_bins[bin_idx];
    if (s) {
        uint32_t nw = ((uint32_t)s->num_slots + 63U) >> 6;
        uint32_t w = s->hint_word;
        while (w < nw && s->bm[w] == 0) w++;
        if (w < nw) {
            uint64_t bits = s->bm[w];
            uint32_t b = fa_ctz64(bits);
            s->bm[w] = bits & (bits - 1ULL);
            s->hint_word = (uint16_t)(s->bm[w] ? w : (w + 1U));
            if (--s->free_count == 0) {
                os_slab_unlink(s);
            }
            uint32_t slot = (w << 6) + b;
            void *p = s->base + (size_t)slot * ssz;
            fa_unlock(&os_lock);
            if (zero) memset(p, 0, ssz);
            else if (req_size < ssz) memset((uint8_t *)p + req_size, 0, ssz - req_size);
            SetLastError(saved_err);
            return p;
        }
    }
    fa_unlock(&os_lock);

    // Allocate 64 KiB OS slab and metadata outside os_lock (respects meta_lock -> os_lock order)
    uint8_t *raw = (uint8_t *)VirtualAlloc(NULL, PAGE_SIZE_FA, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!raw || (((uintptr_t)raw & (PAGE_SIZE_FA - 1ULL)) != 0)) {
        if (raw) VirtualFree(raw, 0, MEM_RELEASE);
        return os_fallback_alloc(req_size, fb_align, zero);
    }
    s = (OsSlab *)meta_alloc(sizeof(OsSlab), NULL);
    if (!s) {
        VirtualFree(raw, 0, MEM_RELEASE);
        return os_fallback_alloc(req_size, fb_align, zero);
    }
    uint16_t nslots = (uint16_t)(PAGE_SIZE_FA / ssz);
    if (nslots == 0) nslots = 1;
    uint32_t full_w = nslots >> 6;
    uint32_t rem_b  = nslots & 63U;
    uint32_t nwords = full_w + (rem_b ? 1U : 0U);
    s->base       = raw;
    s->prev       = NULL;
    s->next       = NULL;
    s->slot_size  = ssz;
    s->num_slots  = nslots;
    s->free_count = (uint16_t)(nslots - 1U);
    s->hint_word  = 0;
    s->bin_idx    = bin_idx;
    for (uint32_t i = 0; i < nwords; i++) s->bm[i] = ~0ULL;
    if (rem_b) s->bm[full_w] = (1ULL << rem_b) - 1ULL;
    s->bm[0] &= ~1ULL; // claim slot 0
    if (s->bm[0] == 0) s->hint_word = 1;

    fa_lock(&os_lock);
    uint32_t dst = os_table_insert_locked(raw, raw, ssz, s);
    if (dst == UINT32_MAX) {
        fa_unlock(&os_lock);
        VirtualFree(raw, 0, MEM_RELEASE);
        meta_free(s, sizeof(OsSlab));
        fa_set_errno(ENOMEM);
        return NULL;
    }
    fa_atomic_store_u32(&os_slab_count, os_slab_count + 1U);
    if (s->free_count > 0) {
        os_slab_link(s);
    }
    fa_unlock(&os_lock);
    SetLastError(saved_err);
    return raw; // fresh VirtualAlloc is already zero-filled
}

static int os_fallback_free(void *p) {
    if (FA_UNLIKELY(p == OS_TOMBSTONE)) return 0;
    // 1-cycle lock-free fast path for non-pool Windows HeapFree / CRT free pointers
    if (FA_LIKELY(fa_atomic_load_u32(&os_count) == 0)) return 0;

    uintptr_t base64k = (uintptr_t)p & ~(PAGE_SIZE_FA - 1ULL);
    int may_direct = (((uintptr_t)p & 4095ULL) == 0) &&
                     (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)(uintptr_t)p) & 1023U)]) != 0);
    int may_slab = (fa_atomic_load_u32(&os_slab_count) != 0) &&
                   (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)base64k) & 1023U)]) != 0);
    if (FA_LIKELY(!may_direct && !may_slab)) return 0;

    if (!fa_lock(&os_lock)) return 1;
    OsAllocEntry *e = may_slab ? os_table_find((void *)base64k) : NULL;
    if (e && e->slab) {
        OsSlab *s = e->slab;
        uintptr_t coff = (uintptr_t)p - base64k;
        uint32_t slot = (uint32_t)(coff / s->slot_size);
        if (FA_UNLIKELY(slot >= s->num_slots || (size_t)slot * s->slot_size != coff)) {
            fa_unlock(&os_lock);
            abort();
        }
        uint32_t w = slot >> 6;
        uint32_t b = slot & 63U;
        uint64_t bit = 1ULL << b;
        if (FA_UNLIKELY((s->bm[w] & bit) != 0)) {
            fa_unlock(&os_lock);
            abort();
        }
        s->bm[w] |= bit;
        if (w < s->hint_word) s->hint_word = (uint16_t)w;
        uint16_t fc = ++s->free_count;
        if (fc == 1U && s->num_slots > 1U) {
            os_slab_link(s);
        }
        if (fc == s->num_slots) {
            if (s->num_slots > 1U) os_slab_unlink(s);
            void *raw = e->base;
            e->user_ptr = OS_TOMBSTONE;
            e->base     = NULL;
            e->slab     = NULL;
            fa_atomic_store_u32(&os_count, os_count - 1U);
            fa_atomic_store_u32(&os_slab_count, os_slab_count - 1U);
            os_filter_dec(base64k);
            fa_unlock(&os_lock);
            DWORD saved_err = GetLastError();
            VirtualFree(raw, 0, MEM_RELEASE);
            SetLastError(saved_err);
            meta_free(s, sizeof(OsSlab));
            return 1;
        }
        fa_unlock(&os_lock);
        return 1;
    }
    e = may_direct ? os_table_find(p) : NULL;
    if (e && !e->slab) {
        void *base = e->base;
        e->user_ptr = OS_TOMBSTONE;
        e->base     = NULL;
        fa_atomic_store_u32(&os_count, os_count - 1U);
        os_filter_dec((uintptr_t)p);
        fa_unlock(&os_lock);
        DWORD saved_err = GetLastError();
        VirtualFree(base, 0, MEM_RELEASE);
        SetLastError(saved_err);
        return 1;
    }
    fa_unlock(&os_lock);
    return 0;
}

static size_t os_fallback_usable(void *p, int *found) {
    if (FA_UNLIKELY(p == OS_TOMBSTONE)) {
        if (found) *found = 0;
        return 0;
    }
    if (FA_LIKELY(fa_atomic_load_u32(&os_count) == 0)) {
        if (found) *found = 0;
        return 0;
    }
    uintptr_t base64k = (uintptr_t)p & ~(PAGE_SIZE_FA - 1ULL);
    int may_direct = (((uintptr_t)p & 4095ULL) == 0) &&
                     (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)(uintptr_t)p) & 1023U)]) != 0);
    int may_slab = (fa_atomic_load_u32(&os_slab_count) != 0) &&
                   (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)base64k) & 1023U)]) != 0);
    if (FA_LIKELY(!may_direct && !may_slab)) {
        if (found) *found = 0;
        return 0;
    }

    // The table no longer changes when the owner of the lock is gone
    int locked = fa_lock(&os_lock);
    size_t u = 0;
    int hit = 0;
    OsAllocEntry *e = may_slab ? os_table_find((void *)base64k) : NULL;
    if (e && e->slab) {
        OsSlab *s = e->slab;
        uintptr_t coff = (uintptr_t)p - base64k;
        uint32_t slot = (uint32_t)(coff / s->slot_size);
        if (slot < s->num_slots && (size_t)slot * s->slot_size == coff &&
            (s->bm[slot >> 6] & (1ULL << (slot & 63U))) == 0) {
            u = s->slot_size;
        }
        hit = 1;
    } else {
        e = may_direct ? os_table_find(p) : NULL;
        if (e && !e->slab) {
            u = e->usable;
            hit = 1;
        }
    }
    if (locked) fa_unlock(&os_lock);
    if (found) *found = hit;
    return u;
}

// Returns the unused tail pages of a fallback block to Windows, and its new usable size
static size_t os_fallback_shrink(void *p, size_t size, size_t cap) {
    size_t keep = (size + 4095ULL) & ~4095ULL;
    if (keep == 0) keep = 4096ULL;
    if (keep >= cap || !fa_lock(&os_lock)) return cap;
    OsAllocEntry *e = os_table_find(p);
    if (e && !e->slab) {
        DWORD saved_err = GetLastError();
        if (VirtualFree((uint8_t *)p + keep, cap - keep, MEM_DECOMMIT)) {
            e->usable = keep;
            cap = keep;
        }
        SetLastError(saved_err);
    }
    fa_unlock(&os_lock);
    return cap;
}

static void *large_span_alloc(size_t size, size_t align, int zero) {
    if (FA_UNLIKELY(size > (1ULL << 46))) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    if (align > PAGE_SIZE_FA) {
        return os_fallback_alloc(size, align, zero);
    }
    size_t aligned_req = (size + 63ULL) & ~63ULL;
    if (aligned_req == 0) aligned_req = 64ULL;
    size_t npages_sz = (aligned_req + PAGE_SIZE_FA - 1ULL) >> PAGE_SHIFT;
    if (npages_sz == 0) npages_sz = 1ULL;
    if (npages_sz > (size_t)pool_total_pages) {
        return os_fallback_alloc(size, align, zero);
    }
    uint32_t npages = (uint32_t)npages_sz;

    int is_fresh = 0;
    int32_t start = pool_alloc_pages(npages, &is_fresh);
    if (FA_UNLIKELY(start < 0)) {
        return os_fallback_alloc(size, align, zero);
    }

    size_t span_bytes = (size_t)npages << PAGE_SHIFT;
    size_t slack = span_bytes - aligned_req;
    uint16_t bias = 0;
    if (cfg_slack_col && align <= 64ULL && slack >= 64ULL) {
        uint32_t max_lines = (uint32_t)(slack >> 6);
        if (max_lines > 255U) max_lines = 255U;
        uint32_t seq = fa_atomic_fetch_add_u32(&large_color_seq, 1U);
        bias = (uint16_t)(((seq * 37U) % (max_lines + 1U)) << 6);
    }

    PageMeta *pm = &page_metas[start];
    pm->head_page    = (uint32_t)start;
    pm->free_count   = npages;
    pm->base_bias    = bias;
    for (uint32_t k = 1; k < npages; k++) {
        page_metas[start + (int32_t)k].head_page = (uint32_t)start;
        fa_atomic_store_u8(&page_metas[start + (int32_t)k].kind, KIND_LARGE_TAIL);
    }
    fa_atomic_store_u8(&pm->kind, KIND_LARGE_HEAD);

    void *p = pool_base + ((size_t)(uint32_t)start << PAGE_SHIFT) + bias;
    size_t usable = span_bytes - bias;
    // Invariant Z: keep slack zeroed on recycled spans so HeapSize / _recalloc_base invariants hold
    if (!is_fresh) {
        if (zero) memset(p, 0, usable);
        else if (size < usable) memset((uint8_t *)p + size, 0, usable - size);
    }
    return p;
}
