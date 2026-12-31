// ============================================================================
// Periodic Self-Deterministic EntityOrderList Re-Linking (FA_EOL_SORT)
// Relaxes vanilla checksum compatibility while preserving strict run-to-run
// determinism. Zero entity moves, zero dangling pointers, 60 FPS unchanged.
//
// Modes (FA_EOL_SORT, default 0; 7 with FA_RELAXED=1):
//   0 = off
//   1 = Inserter sorted by pool/node address
//   2 = All 8 hot lists sorted by pool/node address
//   3 = Inserter sorted by target (pickup ? pickup : drop) + node address;
//       other 7 hot lists by node address
//   4 = All 8 hot lists sorted by 2D Morton (pos.x, pos.y) (address-independent)
//   5 = All 8 hot lists sorted by Chunk Morton + node address
//   6 = Diagnostic (mode 2 + QPC timing & inversion counters)
//   7 = Address-independent row-major (cx, cy) + unitNumber (skips Projectile & Radar)
//   8 = Address-independent unitNumber only (skips Projectile & Radar)
//   9 = Address-independent row-major (cy, cx) + unitNumber (skips Projectile & Radar)
//
// FA_EOL_SORT_PERIOD = ticks between staggered sorts per list (default 64, [1..4096])
// ============================================================================

typedef struct FaEolNode {
    struct FaEolNode *next;
    struct FaEolNode *prev;
} FaEolNode;

typedef struct {
    uint64_t   key;
    FaEolNode *node;
} FaEolSortItem;

typedef struct {
    void    *sent;
    uint32_t calls;
    uint32_t slot_id;
} FaEolSortSlot;

#define EOL_SORT_MAX_SLOTS   512U
#define EOL_SORT_INIT_CAP    65536U
#define EOL_SORT_MAX_NODES   (1U << 20)
#define EOL_SORT_MIN_NODES   64U

static FaEolSortSlot  eol_sort_slots[EOL_SORT_MAX_SLOTS];
static uint32_t       eol_sort_next_id = 0;
static FaEolSortItem *eol_sort_buf_a   = NULL;
static FaEolSortItem *eol_sort_buf_b   = NULL;
static size_t         eol_sort_cap     = 0;
static int            eol_sort_in_progress = 0;

static uint64_t sort_stat_sorts;
static uint64_t sort_stat_nodes;
static uint64_t sort_stat_skips;
static uint64_t sort_stat_already;
static uint64_t sort_stat_aborts;
static uint64_t sort_stat_inversions;
static uint64_t sort_stat_pairs;
static uint64_t sort_stat_ns;

FA_INLINE uint64_t eol_part1by1_32(uint32_t v) {
    uint64_t x = v;
    x = (x | (x << 16)) & 0x0000FFFF0000FFFFULL;
    x = (x | (x <<  8)) & 0x00FF00FF00FF00FFULL;
    x = (x | (x <<  4)) & 0x0F0F0F0F0F0F0F0FULL;
    x = (x | (x <<  2)) & 0x3333333333333333ULL;
    x = (x | (x <<  1)) & 0x5555555555555555ULL;
    return x;
}

FA_INLINE uint64_t eol_morton64(uint32_t x, uint32_t y) {
    return eol_part1by1_32(x) | (eol_part1by1_32(y) << 1);
}

FA_INLINE uint32_t eol_morton32(uint16_t x, uint16_t y) {
    uint32_t ax = x;
    uint32_t ay = y;
    ax = (ax | (ax << 8)) & 0x00FF00FFU;
    ax = (ax | (ax << 4)) & 0x0F0F0F0FU;
    ax = (ax | (ax << 2)) & 0x33333333U;
    ax = (ax | (ax << 1)) & 0x55555555U;
    ay = (ay | (ay << 8)) & 0x00FF00FFU;
    ay = (ay | (ay << 4)) & 0x0F0F0F0FU;
    ay = (ay | (ay << 2)) & 0x33333333U;
    ay = (ay | (ay << 1)) & 0x55555555U;
    return ax | (ay << 1);
}

static int eol_sort_ensure_buf(size_t need) {
    if (need <= eol_sort_cap && eol_sort_buf_a && eol_sort_buf_b) return 1;
    size_t new_cap = (eol_sort_cap > 0) ? eol_sort_cap : EOL_SORT_INIT_CAP;
    while (new_cap < need) {
        if (new_cap >= EOL_SORT_MAX_NODES) return 0;
        new_cap <<= 1;
    }
    if (new_cap > EOL_SORT_MAX_NODES) new_cap = EOL_SORT_MAX_NODES;
    size_t bytes = new_cap * sizeof(FaEolSortItem);
    FaEolSortItem *na = (FaEolSortItem *)VirtualAlloc(NULL, bytes,
                                                      MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!na) return 0;
    FaEolSortItem *nb = (FaEolSortItem *)VirtualAlloc(NULL, bytes,
                                                      MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!nb) {
        VirtualFree(na, 0, MEM_RELEASE);
        return 0;
    }
    if (eol_sort_buf_a && eol_sort_cap > 0) {
        memcpy(na, eol_sort_buf_a, eol_sort_cap * sizeof(FaEolSortItem));
        VirtualFree(eol_sort_buf_a, 0, MEM_RELEASE);
    }
    if (eol_sort_buf_b && eol_sort_cap > 0) {
        VirtualFree(eol_sort_buf_b, 0, MEM_RELEASE);
    }
    eol_sort_buf_a = na;
    eol_sort_buf_b = nb;
    eol_sort_cap   = new_cap;
    return 1;
}

FA_INLINE uint64_t eol_sort_key(const FaEolNode *node, int eol_idx,
                                uint32_t node_off, int mode, uintptr_t pbase) {
    if (mode >= 7 && mode <= 9) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        int32_t px = 0, py = 0;
        if (fa_eol_pos.valid) {
            memcpy(&px, ent + fa_eol_pos.pos_x_off, 4);
            memcpy(&py, ent + fa_eol_pos.pos_y_off, 4);
        }
        const uint64_t cx = (uint64_t)(uint16_t)((px >> 13) + 0x8000);
        const uint64_t cy = (uint64_t)(uint16_t)((py >> 13) + 0x8000);
        const uint64_t pos_tie = ((uint64_t)(uint16_t)(px >> 4) << 16) | (uint16_t)(py >> 4);
        if (eol_idx == EOL_IDX_ASTEROID || fa_eol_pos.unit_num_off == 0U) {
            if (mode == 9) return (cy << 48) | (cx << 32) | pos_tie;
            return (cx << 48) | (cy << 32) | pos_tie;
        }
        uint64_t unit_num = 0;
        memcpy(&unit_num, ent + fa_eol_pos.unit_num_off, 8);
        if (mode == 8) return unit_num;
        if (mode == 9) return (cy << 48) | (cx << 32) | (unit_num & 0xFFFFFFFFULL);
        return (cx << 48) | (cy << 32) | (unit_num & 0xFFFFFFFFULL);
    }
    const uint64_t node_key = ((uint64_t)((uintptr_t)node - pbase)) >> 4;
    if (mode == 3 && eol_idx == EOL_IDX_INSERTER && fa_eol_pos.ins_tgt_valid) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        const void *pickup = (const void *)(uintptr_t)fa_read_u64(ent + 0x198U);
        const void *drop   = (const void *)(uintptr_t)fa_read_u64(ent + 0x1d0U);
        const void *tgt    = pickup ? pickup : drop;
        const uint64_t tgt_key = tgt ? (((uint64_t)((uintptr_t)tgt - pbase)) >> 6) : 0xFFFFFFFFULL;
        return (tgt_key << 32) | (node_key & 0xFFFFFFFFULL);
    }
    if (mode == 4 && fa_eol_pos.valid) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        int32_t px = 0, py = 0;
        memcpy(&px, ent + fa_eol_pos.pos_x_off, 4);
        memcpy(&py, ent + fa_eol_pos.pos_y_off, 4);
        return eol_morton64((uint32_t)px ^ 0x80000000U, (uint32_t)py ^ 0x80000000U);
    }
    if (mode == 5 && fa_eol_pos.valid) {
        const uint8_t *ent = (const uint8_t *)node - node_off;
        int32_t px = 0, py = 0;
        memcpy(&px, ent + fa_eol_pos.pos_x_off, 4);
        memcpy(&py, ent + fa_eol_pos.pos_y_off, 4);
        int32_t cx = px >> 13;
        int32_t cy = py >> 13;
        uint32_t cm = eol_morton32((uint16_t)(cx + 0x8000), (uint16_t)(cy + 0x8000));
        return ((uint64_t)cm << 32) | (node_key & 0xFFFFFFFFULL);
    }
    return node_key;
}

static int eol_sort_list_impl(void *sent_v, int eol_idx, uint32_t node_off, int mode) {
    FaEolNode *sent = (FaEolNode *)sent_v;
    if (!sent || sent->next == sent) return 0;

    if (!eol_sort_ensure_buf(EOL_SORT_INIT_CAP)) {
        sort_stat_aborts++;
        return -1;
    }

    const uintptr_t pbase = (uintptr_t)pool_base;
    FaEolNode *prev = sent;
    FaEolNode *cur  = sent->next;
    size_t n = 0;
    uint64_t first_key = 0;
    uint64_t prev_key  = 0;
    uint64_t k_diff    = 0;
    uint64_t inv       = 0;

    while (cur != sent) {
        if (!cur || cur->prev != prev || n >= EOL_SORT_MAX_NODES) {
            sort_stat_aborts++;
            return -1;
        }
        if (n >= eol_sort_cap) {
            if (!eol_sort_ensure_buf(n + 1U)) {
                sort_stat_aborts++;
                return -1;
            }
        }
        uint64_t key = eol_sort_key(cur, eol_idx, node_off, mode, pbase);
        eol_sort_buf_a[n].key  = key;
        eol_sort_buf_a[n].node = cur;
        if (n == 0) {
            first_key = key;
        } else {
            k_diff |= (key ^ first_key);
            if (key < prev_key) inv++;
        }
        prev_key = key;
        prev = cur;
        cur  = cur->next;
        n++;
    }
    if (sent->prev != prev) {
        sort_stat_aborts++;
        return -1;
    }

    if (n < EOL_SORT_MIN_NODES) {
        sort_stat_skips++;
        return 0;
    }
    if (inv == 0) {
        sort_stat_already++;
        return 0;
    }

    if (mode == 6) {
        sort_stat_inversions += inv;
        sort_stat_pairs += (n - 1U);
    }

    // Adaptive-byte 8-bit LSD radix sort
    FaEolSortItem *src = eol_sort_buf_a;
    FaEolSortItem *dst = eol_sort_buf_b;
    uint32_t counts[256];
    for (unsigned b = 0; b < 8U; b++) {
        unsigned shift = b * 8U;
        if (((k_diff >> shift) & 0xFFULL) == 0ULL) continue;
        memset(counts, 0, sizeof(counts));
        for (size_t i = 0; i < n; i++) {
            counts[(src[i].key >> shift) & 0xFFULL]++;
        }
        uint32_t sum = 0;
        for (unsigned c = 0; c < 256U; c++) {
            uint32_t v = counts[c];
            counts[c] = sum;
            sum += v;
        }
        for (size_t i = 0; i < n; i++) {
            unsigned bucket = (unsigned)((src[i].key >> shift) & 0xFFULL);
            dst[counts[bucket]++] = src[i];
        }
        FaEolSortItem *tmp = src;
        src = dst;
        dst = tmp;
    }

    // Re-link circular doubly-linked list in sorted order
    FaEolNode *p = sent;
    for (size_t i = 0; i < n; i++) {
        FaEolNode *nd = src[i].node;
        p->next  = nd;
        nd->prev = p;
        p = nd;
    }
    p->next    = sent;
    sent->prev = p;

    sort_stat_sorts++;
    sort_stat_nodes += n;
    eol_sort_active = 1;
    return 1;
}

static FaEolSortSlot *eol_sort_find_slot(void *sent) {
    uint64_t h = (uint64_t)(uintptr_t)sent;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    uint32_t idx = (uint32_t)h & (EOL_SORT_MAX_SLOTS - 1U);
    for (uint32_t step = 0; step < EOL_SORT_MAX_SLOTS; step++) {
        FaEolSortSlot *sl = &eol_sort_slots[(idx + step) & (EOL_SORT_MAX_SLOTS - 1U)];
        if (sl->sent == sent) return sl;
        if (!sl->sent) {
            sl->sent    = sent;
            sl->calls   = 0;
            sl->slot_id = eol_sort_next_id++;
            return sl;
        }
    }
    return NULL;
}

static void eol_sort_maybe(void *sent, int eol_idx, uint32_t node_off) {
    const int mode = cfg_eol_sort;
    if (mode <= 0 || !sent) return;
    if (mode == 1 && eol_idx != EOL_IDX_INSERTER) return;
    if (mode >= 7 && mode <= 9 &&
        (eol_idx == EOL_IDX_PROJECTILE || eol_idx == EOL_IDX_RADAR)) return;
    if ((mode == 4 || mode == 5 || (mode >= 7 && mode <= 9)) && !fa_eol_pos.valid) return;
    if (mode == 3 && eol_idx == EOL_IDX_INSERTER && !fa_eol_pos.ins_tgt_valid) return;
    if (FA_UNLIKELY(eol_sort_in_progress)) return;
    if (FA_UNLIKELY(fa_atomic_load_i32_relaxed(&eol_sort_reset_pending) != 0)) {
        if (fa_atomic_xchg_i32(&eol_sort_reset_pending, 0) != 0) {
            memset(eol_sort_slots, 0, sizeof(eol_sort_slots));
            eol_sort_next_id = 0;
        }
    }

    FaEolSortSlot *sl = eol_sort_find_slot(sent);
    if (!sl) return;
    uint32_t c = sl->calls++;
    uint32_t period = (uint32_t)cfg_eol_sort_period;
    if (period == 0U) period = 64U;
    if (c != 0U && ((c + sl->slot_id) % period) != 0U) return;

    eol_sort_in_progress = 1;
    if (mode == 6) {
        LARGE_INTEGER freq, t0, t1;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
        (void)eol_sort_list_impl(sent, eol_idx, node_off, mode);
        QueryPerformanceCounter(&t1);
        if (freq.QuadPart > 0 && t1.QuadPart >= t0.QuadPart) {
            uint64_t dt = (uint64_t)(t1.QuadPart - t0.QuadPart);
            uint64_t f  = (uint64_t)freq.QuadPart;
            sort_stat_ns += (dt / f) * 1000000000ULL + ((dt % f) * 1000000000ULL) / f;
        }
    } else {
        (void)eol_sort_list_impl(sent, eol_idx, node_off, mode);
    }
    eol_sort_in_progress = 0;
}

static void fa_eol_sort_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    if (cfg_eol_sort <= 0) return;
    int n = snprintf(buf, cap,
        "[FA EOL SORT] m=%d on=%d p=%d pos=%u(px=0x%x,py=0x%x,un=0x%x) sorts=%llu nodes=%llu skips=%llu alr=%llu aborts=%llu",
        cfg_eol_sort, eol_sort_active, cfg_eol_sort_period,
        (unsigned)fa_eol_pos.valid,
        (unsigned)fa_eol_pos.pos_x_off,
        (unsigned)fa_eol_pos.pos_y_off,
        (unsigned)fa_eol_pos.unit_num_off,
        (unsigned long long)sort_stat_sorts,
        (unsigned long long)sort_stat_nodes,
        (unsigned long long)sort_stat_skips,
        (unsigned long long)sort_stat_already,
        (unsigned long long)sort_stat_aborts);
    if (n <= 0 || (size_t)n >= cap) return;
    if (cfg_eol_sort == 6) {
        double inv_pct = sort_stat_pairs > 0
            ? (100.0 * (double)sort_stat_inversions / (double)sort_stat_pairs) : 0.0;
        int m = snprintf(buf + n, cap - (size_t)n, " inv=%.1f%% us=%llu",
                         inv_pct, (unsigned long long)(sort_stat_ns / 1000ULL));
        if (m > 0) n += m;
    }
    if ((size_t)n + 1U < cap) {
        buf[n++] = '\n';
        buf[n]   = '\0';
    }
}
