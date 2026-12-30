// Win64 Chart::requestToChartChunkInternal and updateGameStateInternal.
// The outer request method still propagates sharing. Only an existing
// priority bucket with spare capacity can be modified here.
static int cfg_chart_batch, chart_batch_active;
static uint64_t chart_submitted, chart_drained;
typedef void (__cdecl *ChartRequest)(uint8_t *, const void *, unsigned);
static ChartRequest chart_native;

static uint8_t *chart_at(const uint8_t *grid, uint64_t pos) {
    int32_t x = (int32_t)pos, y = (int32_t)(pos >> 32);
    int32_t lo = fa_rscan_read_i32_at(grid, 32);
    if (x < lo || x >= fa_rscan_read_i32_at(grid, 36)) return NULL;
    const uint8_t *cols = fa_rscan_read_ptr_at(grid, 24);
    if (!cols) return NULL;
    const uint8_t *col = cols + 16 * ((int64_t)x - lo);
    lo = fa_rscan_read_i32_at(col, 8);
    if (y < lo || y >= fa_rscan_read_i32_at(col, 12)) return NULL;
    const uint8_t *cells = fa_rscan_read_ptr_at(col, 0);
    return cells ? (uint8_t *)fa_read_u64(cells + 8 * ((int64_t)y - lo)) : NULL;
}

static uint64_t *chart_bit(uint8_t *chart, uint64_t pos, uint64_t *mask) {
    uint64_t k = fa_morton_index_bmi2((int32_t)pos, (int32_t)(pos >> 32));
    uintptr_t begin = fa_read_u64(chart + 0x58), end = fa_read_u64(chart + 0x60);
    if (!begin || end <= begin || (k >> 6) >= (end - begin) / 8) return NULL;
    *mask = UINT64_C(1) << (k & 63);
    return (uint64_t *)begin + (k >> 6);
}

typedef struct {
    uint64_t *data;
    uint32_t cap, head, size;
} ChartDeque;

static int chart_submit(uint8_t *chart, uint64_t pos, unsigned priority) {
    uint64_t mask;
    uint64_t *word = chart_bit(chart, pos, &mask);
    if (!word) return 0;
    if (*word & mask) return 1;
    const uint8_t *sub = chart_at(chart, pos);
    uint64_t key = sub ? fa_read_u64(sub) : 0;
    // MSVC std::map uses a nil sentinel whose parent is the root.
    uint8_t *nil = (uint8_t *)fa_read_u64(chart + 0x70);
    if (!nil) return 0;
    uint8_t *node = (uint8_t *)fa_read_u64(nil + 8);
    while (node && node != nil) {
        uint64_t tick = fa_read_u64(node + 32);
        if (key == tick) {
            ChartDeque *q = (ChartDeque *)(node + 0x28);
            if (!q->data || q->cap > INT32_MAX || q->head >= q->cap || q->size >= q->cap)
                return 0;
            uint32_t slot = q->head + q->size;
            if (slot >= q->cap) slot -= q->cap;
            if (!priority) { // high priority goes to the front
                slot = q->head ? q->head - 1 : q->cap - 1;
                q->head = slot;
            }
            *word |= mask;
            q->data[slot] = pos;
            ++q->size;
            return 1;
        }
        node = (uint8_t *)fa_read_u64(node + (key < tick ? 0 : 16));
    }
    return 0;
}

static void __cdecl chart_request(uint8_t *chart, const void *xy, unsigned priority) {
    if (!chart_submit(chart, fa_read_u64((const uint8_t *)xy), priority))
        chart_native(chart, xy, priority);
    else if (cfg_stats >= 2) fa_atomic_fetch_add_u64(&chart_submitted, 1);
}

// The loop has already computed the tick budget from the original lengths.
// A strictly older chunk only refreshes the timestamp, clears its bit and
// erases index 0. Stop at the first other case, leaving at least one entry
// so native code always owns the iterator, bucket lifetime and event path.
static void chart_drain(uint8_t *chart, const uint8_t *surface, uint8_t *node, uint32_t index) {
    ChartDeque *q = (ChartDeque *)(node + 0x28);
    if (index || q->size < 2 || q->size > q->cap || q->cap > INT32_MAX ||
        q->head >= q->cap || !q->data) return;
    const uint8_t *map = fa_rscan_read_ptr_at(surface, 0xd0);
    uint64_t now = fa_read_u64(map + 0x1b0);
    struct { uint64_t pos; uint8_t *sub, *chunk; } ring[16];
    uint32_t in = 0, out = 0, limit = q->size - 1;
    while (out < limit) {
        if (in < limit) {
            uint32_t slot = q->head + in;
            if (slot >= q->cap) slot -= q->cap;
            uint64_t pos = q->data[slot];
            unsigned j = in++ & 15;
            ring[j].pos = pos;
            ring[j].sub = chart_at(chart, pos);
            ring[j].chunk = chart_at(surface, pos);
            if (ring[j].sub) fa_prefetch_t0(ring[j].sub);
            if (ring[j].chunk) fa_prefetch_t0(ring[j].chunk + 0x14a8);
            if (in - out < 16) continue;
        }
        unsigned j = out & 15;
        uint8_t *sub = ring[j].sub, *c = ring[j].chunk;
        if (!sub || !c || fa_read_u64(c + 0x14a8) >= fa_read_u64(sub)) break;
        uint64_t mask;
        uint64_t *word = chart_bit(chart, ring[j].pos, &mask);
        if (!word || !(*word & mask)) break;
        memcpy(sub, &now, 8);
        *word &= ~mask;
        ++out;
    }
    if (out) {
        q->head += out;
        if (q->head >= q->cap) q->head -= q->cap;
        q->size -= out;
        if (cfg_stats >= 2) fa_atomic_fetch_add_u64(&chart_drained, out);
    }
}

static void install_chart_batch(void) {
    if (!fa_2128 || !cfg_chart_batch || chart_batch_active || !fa_has_bmi2()) return;
    uintptr_t submit = exe_base + 0x256d10, drain = exe_base + 0x255cf0;
    static const uint8_t args[] = {
        0x4c,0x89,0xf9,      // rcx = r15 (chart)
        0x48,0x8b,0x55,0x68, // rdx = surface
        0x4d,0x89,0xf0,      // r8 = r14 (map node)
        0x41,0x89,0xf1       // r9d = esi (index)
    };
    void *orig = fa_build_trampoline(submit, 0x17f);
    if (!orig) return;
    uint8_t *stub = fa_inside_bridge(drain, 16, args, sizeof(args), (uintptr_t)chart_drain,
                                     NULL, 0, 0);
    if (stub) {
        FaPatch patches[2] = {fa_jump_patch(submit, (uintptr_t)chart_request),
                              fa_jump_patch(drain, (uintptr_t)stub)};
        chart_native = (ChartRequest)(uintptr_t)orig;
        if (fa_apply_patches(patches, 2)) {
            chart_batch_active = 1;
            return;
        }
        chart_native = NULL;
        VirtualFree(stub, 0, MEM_RELEASE);
    }
    VirtualFree(orig, 0, MEM_RELEASE);
}
