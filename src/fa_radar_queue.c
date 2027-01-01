static int cfg_radar_queue;
static volatile int32_t rq_dirty;
// Included from fa_radar_scan.c. Only the choice of sector is cached.
// All requests, events and changes to the chart still happen in Radar::update.
#define FA_RQ_SET_BITS 4
#define FA_RQ_SETS (1U << FA_RQ_SET_BITS)
#define FA_RQ_WAYS 16

typedef struct {
    uint64_t tick[FA_RSCAN_MAX];  // indexed by native ring rank
    uint16_t rank[FA_RSCAN_MAX];  // min heap, then pending ranks
    int active;
} FaRqHeap;

typedef struct {
    uintptr_t chart, surface;     // identity only, never dereferenced
    uint64_t center, generation, used;
    int radius;
} FaRqKey;

typedef struct {
    FaRqKey keys[FA_RQ_SETS][FA_RQ_WAYS];
    FaRqHeap heaps[FA_RQ_SETS][FA_RQ_WAYS];
    uint64_t serial;
} FaRqCache;

typedef struct {
    uint64_t builds, hits, evictions, holes, refreshes, parked, restored;
    uint64_t checks, mismatches, unexpected, busy, rejected;
} FaRqStats;

static FaRqCache *rq_cache;
static FaRqStats rq_stats;
static uint64_t rq_generation;
static volatile int32_t rq_busy;
static int rq_disabled;

static inline int rq_before(const FaRqHeap *q, unsigned a, unsigned b) {
    return q->tick[a] < q->tick[b] || (q->tick[a] == q->tick[b] && a < b);
}

static inline void rq_sink(FaRqHeap *q, int i) {
    uint16_t rank = q->rank[i];
    for (int c = 2*i + 1; c < q->active; c = 2*i + 1) {
        if (c + 1 < q->active && rq_before(q, q->rank[c+1], q->rank[c])) c++;
        if (!rq_before(q, q->rank[c], rank)) break;
        q->rank[i] = q->rank[c];
        i = c;
    }
    q->rank[i] = rank;
}

static inline int rq_pending(const uint64_t *bits, uint64_t words, uint64_t z) {
    return (z >> 6) < words && ((bits[z >> 6] >> (z & 63U)) & 1ULL);
}

static inline const uint64_t *rq_cell(const uintptr_t *grid, int x, int y) {
    return *(const uint64_t *const *)(grid[x] + (uintptr_t)y * sizeof(uint64_t *));
}

// Every saved tick is a lower bound. On a hit, only the minimum needs a
// fresh timestamp. A current, non-pending minimum wins even with stale ties.
// No Chart storage survives a call. Rebuilds require a fully populated square,
// including pending cells, since a hole takes priority over *any* old tick.
static int rq_select(const uint8_t *chart, const uint8_t *radar, uint64_t center,
                     int r, const uintptr_t *grid, const uint64_t *ax, const uint64_t *ay,
                     const uint64_t *bits, uint64_t words, int32_t cx, int32_t cy,
                     uint64_t *result) {
    if (fa_atomic_xchg_i32(&rq_dirty, 0)) ++rq_generation;
    uint64_t generation = rq_generation;
    uintptr_t surface = (uintptr_t)fa_rscan_read_ptr_at(radar, fa_radar_scan.ent_surf_off);
    uint64_t hash = center ^ ((uintptr_t)chart >> 3) ^ (uint64_t)r;
    unsigned set = ((hash ^ (hash >> 29)) * 0x9e3779b97f4a7c15ULL) >> (64 - FA_RQ_SET_BITS);
    FaRqKey *keys = rq_cache->keys[set];
    int way = 0, hit = 0;
    for (int w = 0; w < FA_RQ_WAYS; w++) {
        FaRqKey *k = &keys[w];
        if (k->generation == generation && k->radius == r && k->chart == (uintptr_t)chart &&
            k->surface == surface && k->center == center) {
            way = w;
            hit = 1;
            break;
        }
        if (!k->radius || k->generation != generation ||
            (keys[way].radius && keys[way].generation == generation && k->used < keys[way].used))
            way = w;
    }
    FaRqKey *key = &keys[way];
    FaRqHeap *q = &rq_cache->heaps[set][way];
    int n = (2*r + 1) * (2*r + 1);
    if (!hit) {
        if (key->radius && key->generation == generation) rq_stats.evictions++;
        key->radius = 0;
        for (int k = 0; k < n; k++) {
            uint16_t step = rscan_path_u16[k];
            const uint64_t *sc = rq_cell(grid, step & 255, step >> 8);
            if (!sc) {
                rq_stats.holes++;
                return 0;
            }
            q->tick[k] = *sc;
            q->rank[k] = (uint16_t)k;
        }
        q->active = n;
        for (int i = n/2 - 1; i >= 0; i--) rq_sink(q, i);
        *key = (FaRqKey){(uintptr_t)chart, surface, center, generation, 0, r};
        rq_stats.builds++;
    } else {
        rq_stats.hits++;
    }
    key->used = ++rq_cache->serial;

    // Restore cleared pending roots. Move an already checked pending rank
    // into the vacated slot as the heap grows into its parked suffix.
    for (int i = q->active; i < n; i++) {
        uint16_t k = q->rank[i], step = rscan_path_u16[k];
        int x = step & 255, y = step >> 8;
        if (rq_pending(bits, words, ax[x] | ay[y])) continue;
        const uint64_t *sc = rq_cell(grid, x, y);
        if (!sc || *sc < q->tick[k]) goto unexpected;
        q->tick[k] = *sc;
        int j = q->active++;
        q->rank[i] = q->rank[j];
        while (j > 0 && rq_before(q, k, q->rank[(j-1)/2])) {
            q->rank[j] = q->rank[(j-1)/2];
            j = (j-1)/2;
        }
        q->rank[j] = k;
        rq_stats.restored++;
    }
    *result = center;  // all pending, or all remaining ticks == UINT64_MAX
    while (q->active) {
        uint16_t k = q->rank[0], step = rscan_path_u16[k];
        int x = step & 255, y = step >> 8;
        if (rq_pending(bits, words, ax[x] | ay[y])) {
            q->rank[0] = q->rank[--q->active];
            q->rank[q->active] = k;
            rq_stats.parked++;
        } else {
            const uint64_t *sc = rq_cell(grid, x, y);
            if (!sc || *sc < q->tick[k]) goto unexpected;
            if (*sc == q->tick[k]) {
                if (*sc != UINT64_MAX)
                    *result = fa_rscan_pack_pos(cx + x - FA_RSCAN_M, cy + y - FA_RSCAN_M);
                break;
            }
            q->tick[k] = *sc;
            rq_stats.refreshes++;
        }
        if (q->active) rq_sink(q, 0);
    }
    return !fa_atomic_load_i32(&rq_dirty);

unexpected:
    // A decrease or removal without invalidation violates the cache contract.
    rq_stats.unexpected++;
    rq_disabled = 1;
    return 0;
}

// chartChunkInternal stores the map tick in a previously charted cell.
// Only a backwards write breaks the lower-bound property of the heap.
static int rq_watch_tick(void) {
    uintptr_t pc = exe_base + (fa_2128 == FA_2128_STEAM ? 0x24e7a0 : 0x253d80) + 0x78b;
    if (memcmp((const void *)pc, "\x48\x8b\x4c\x24\x48\x48\x89\x01", 8)) return 0;
    uint8_t *page = fa_alloc_exec_page(pc, 4096);
    if (!page) return 0;
    intptr_t delta = (intptr_t)page - (intptr_t)(pc + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) goto fail;
    // Load RCX before saving scratch. The native xor eax,eax kills flags.
    memcpy(page, (void *)pc, 5);
    memcpy(page + 5, "\x48\x3b\x01\x73\x15\x41\x53\x49\xbb", 9);
    uintptr_t dirty = (uintptr_t)&rq_dirty;
    memcpy(page + 14, &dirty, 8);
    memcpy(page + 22, "\x41\xc7\x03\x01\0\0\0\x41\x5b", 9);
    FaPatch back = fa_jump_patch((uintptr_t)page + 31, pc + 5);
    memcpy(page + 31, back.bytes, 14);
    FaPatch patch = {pc, {0xe9}, 5, 0};
    int32_t rel = (int32_t)delta;
    memcpy(patch.bytes + 1, &rel, 4);
    if (fa_seal_code(page, 4096) && fa_apply_patches(&patch, 1)) return 1;
fail:
    VirtualFree(page, 0, MEM_RELEASE);
    return 0;
}

static void rq_install(void) {
    static const FaMarkSite edits[] = {
        {0x251fd0, 0x24c9f0, 5, 0}, // Chart constructors
        {0x252230, 0x24cc50, 5, 0},
        {0x253b60, 0x24e580, 5, 0}, // destructor
        {0x253a40, 0x24e460, 5, 0}, // flagForDelete
        {0x255630, 0x250050, 5, 0}, // initNewChart
        {0x257b00, 0x252520, 5, 0}, // unchartChunk
        {0x257cd9, 0x2526f9, 5, 0}, // copyFrom after self check
        {0x256eb8, 0x2518d8, 7, 0}  // processClearOrder taken path
    };
    if (rq_watch_tick() && fa_mark_sites(edits, sizeof(edits) / sizeof(edits[0]), &rq_dirty))
        rq_cache = VirtualAlloc(NULL, sizeof(FaRqCache), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}
