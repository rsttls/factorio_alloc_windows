// Win64 2.1.28 Chart::updateGameState outer request loop + updateGameStateInternal drain.
// Uses a 32-entry prefetch ring to overlap sparse Chart/Surface grid lookups and
// caches the last MSVC std::map bucket node across consecutive requests.
static int cfg_chart_batch, chart_batch_active;
static uint64_t chart_submitted, chart_dups, chart_native, chart_drained;
typedef void (__cdecl *ChartRequest)(uint8_t *, const void *, unsigned);
static ChartRequest chart_req_fn;

FA_INLINE uint8_t *chart_cell(const uint8_t *grid, uint64_t pos) {
    int32_t x = (int32_t)pos, y = (int32_t)(pos >> 32);
    int32_t lo = fa_rscan_read_i32_at(grid, 32);
    if (x < lo || x >= fa_rscan_read_i32_at(grid, 36)) return NULL;
    const uint8_t *cols = fa_rscan_read_ptr_at(grid, 24);
    if (!cols) return NULL;
    const uint8_t *col = cols + 16 * ((int64_t)x - lo);
    lo = fa_rscan_read_i32_at(col, 8);
    if (y < lo || y >= fa_rscan_read_i32_at(col, 12)) return NULL;
    const uint8_t *cells = fa_rscan_read_ptr_at(col, 0);
    return cells ? (uint8_t *)(cells + 8 * ((int64_t)y - lo)) : NULL;
}

FA_INLINE uint8_t *chart_at(const uint8_t *grid, uint64_t pos) {
    uint8_t *cell = chart_cell(grid, pos);
    return cell ? (uint8_t *)(uintptr_t)fa_read_u64(cell) : NULL;
}

FA_INLINE uint64_t *chart_bit(uint8_t *chart, uint64_t pos, uint64_t *mask) {
    uint64_t k = fa_morton_index_bmi2((int32_t)pos, (int32_t)(pos >> 32));
    uintptr_t begin = (uintptr_t)fa_read_u64(chart + 0x58);
    uintptr_t end   = (uintptr_t)fa_read_u64(chart + 0x60);
    if (!begin || end <= begin || (k >> 6) >= (end - begin) / 8) return NULL;
    *mask = UINT64_C(1) << (k & 63);
    return (uint64_t *)begin + (k >> 6);
}

typedef struct {
    uint64_t *data;
    uint32_t cap, head, size;
} ChartDeque;

// MSVC std::map<MapTick, CompactDeque<ChunkPosition>> uses a nil sentinel whose parent is root.
FA_INLINE uint8_t *chart_bucket(const uint8_t *chart, uint64_t tick) {
    uint8_t *nil = (uint8_t *)(uintptr_t)fa_read_u64(chart + 0x70);
    if (!nil) return NULL;
    uint8_t *node = (uint8_t *)(uintptr_t)fa_read_u64(nil + 8);
    while (node && node != nil && !node[0x19]) {
        uint64_t key = fa_read_u64(node + 32);
        if (tick == key) return node;
        node = (uint8_t *)(uintptr_t)fa_read_u64(node + (tick < key ? 0 : 16));
    }
    return NULL;
}

// MSVC _Tree_unchecked_const_iterator::operator++ (+0x00 left, +0x08 parent, +0x10 right, +0x19 _Isnil)
FA_INLINE const uint8_t *chart_tree_next(const uint8_t *n) {
    const uint8_t *r = (const uint8_t *)(uintptr_t)fa_read_u64(n + 0x10);
    if (!r[0x19]) {
        n = r;
        for (;;) {
            const uint8_t *l = (const uint8_t *)(uintptr_t)fa_read_u64(n + 0x00);
            if (l[0x19]) break;
            n = l;
        }
        return n;
    }
    const uint8_t *p = (const uint8_t *)(uintptr_t)fa_read_u64(n + 0x08);
    while (!p[0x19] && n == (const uint8_t *)(uintptr_t)fa_read_u64(p + 0x10)) {
        n = p;
        p = (const uint8_t *)(uintptr_t)fa_read_u64(p + 0x08);
    }
    return p;
}

enum { CHART_NATIVE = 0, CHART_APPEND = 1, CHART_DUPLICATE = 2 };

FA_INLINE int chart_submit_one(uint8_t *chart, const uint8_t *xy, uint8_t **last) {
    uint64_t pos = fa_read_u64(xy), mask;
    uint64_t *word = chart_bit(chart, pos, &mask);
    if (!word) return CHART_NATIVE;
    if (*word & mask) return CHART_DUPLICATE;
    const uint8_t *sub = chart_at(chart, pos);
    if (!sub) return CHART_NATIVE;
    uint64_t tick = fa_read_u64(sub);
    uint8_t *node = *last;
    if (!node || fa_read_u64(node + 32) != tick) *last = node = chart_bucket(chart, tick);
    if (!node) return CHART_NATIVE;
    ChartDeque *q = (ChartDeque *)(node + 0x28);
    if (!q->data || q->cap > INT32_MAX || q->head >= q->cap || q->size >= q->cap)
        return CHART_NATIVE;
    uint32_t slot = q->head + q->size;
    if (slot >= q->cap) slot -= q->cap;
    *word |= mask;
    q->data[slot] = pos;
    ++q->size;
    return CHART_APPEND;
}

static void __cdecl chart_submit_batch(uint8_t *chart, const uint8_t *it) {
    ChartRequest chart_req = chart_req_fn;
    const uint8_t *map = (const uint8_t *)(uintptr_t)fa_read_u64(chart + 0x08);
    uint32_t force_id = chart[0x90];
    uintptr_t fbeg = (uintptr_t)fa_read_u64(map + 0x3e8);
    uintptr_t fend = (uintptr_t)fa_read_u64(map + 0x3f0);
    const uint8_t *force = (fbeg && fend > fbeg && force_id < (fend - fbeg) / 8)
        ? (const uint8_t *)(uintptr_t)fa_read_u64((const uint8_t *)(fbeg + 8U * force_id))
        : NULL;
    uint32_t surf_id = fa_read_u32(chart + 0x10);
    uintptr_t sbeg = (uintptr_t)fa_read_u64(map + 0x2c0);
    uintptr_t send = (uintptr_t)fa_read_u64(map + 0x2c8);
    const uint8_t *surf = (sbeg && send > sbeg && surf_id < (send - sbeg) / 8)
        ? (const uint8_t *)(uintptr_t)fa_read_u64((const uint8_t *)(sbeg + 8U * surf_id))
        : NULL;

    uint64_t c_app = 0, c_dup = 0, c_nat = 0;
    if (!force || !surf || force[0x4a]) {
        while (!it[0x19]) {
            chart_req(chart, it + 0x1c, 1);
            c_nat++;
            it = chart_tree_next(it);
        }
    } else {
        const uint8_t *ring[32];
        uint8_t *last = NULL;
        size_t in = 0, out = 0;
        while (!it[0x19] || out != in) {
            if (!it[0x19]) {
                const uint8_t *xy = it + 0x1c;
                ring[in++ & 31] = xy;
                uint64_t pos = fa_read_u64(xy);
                uint8_t *cc = chart_cell(chart, pos);
                uint8_t *sc = chart_cell(surf, pos);
                if (cc) fa_prefetch_t0(cc);
                if (sc) fa_prefetch_t0(sc);
                it = chart_tree_next(it);
                if (in >= 12) {
                    uint64_t p12 = fa_read_u64(ring[(in - 12) & 31]);
                    uint8_t *sub = chart_at(chart, p12);
                    uint8_t *chk = chart_at(surf, p12);
                    if (sub) fa_prefetch_t0(sub);
                    if (chk) fa_prefetch_t0(chk + 0x14a8);
                }
                if (in - out < 32) continue;
            }
            const uint8_t *xy = ring[out++ & 31];
            int action = chart_submit_one(chart, xy, &last);
            if (action == CHART_NATIVE) {
                last = NULL;
                chart_req(chart, xy, 1);
                c_nat++;
            } else if (action == CHART_APPEND) {
                c_app++;
            } else {
                c_dup++;
            }
        }
    }
    if (FA_STATS_DETAIL) {
        fa_atomic_fetch_add_u64(&chart_submitted, c_app);
        fa_atomic_fetch_add_u64(&chart_dups, c_dup);
        fa_atomic_fetch_add_u64(&chart_native, c_nat);
    }
}

// The loop has already computed the tick budget from the original lengths.
// A strictly older chunk only refreshes the timestamp, clears its bit and
// erases index 0. Stop at the first other case, leaving at least one entry
// so native code always owns the iterator, bucket lifetime and event path.
static void __cdecl chart_drain(uint8_t *chart, const uint8_t *surface, uint8_t *node, uint32_t index) {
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
        if (FA_STATS_DETAIL) fa_atomic_fetch_add_u64(&chart_drained, out);
    }
}

static void install_chart_batch(void) {
    if (!fa_2128 || !cfg_chart_batch || chart_batch_active || !fa_has_bmi2()) return;
    int steam = (fa_2128 == FA_2128_STEAM);
    uint32_t req_rva = steam ? 0x251580U : 0x256b60U;
    uintptr_t loop = exe_base + (steam ? 0x2503f0U : 0x2559d0U);
    uintptr_t exit_addr = exe_base + (steam ? 0x250455U : 0x255a35U);
    uintptr_t drain = exe_base + (steam ? 0x250710U : 0x255cf0U);
    chart_req_fn = (ChartRequest)(exe_base + req_rva);

    static const uint8_t expect_loop[18] = {
        0x48,0x8d,0x53,0x1c,             // lea rdx,[rbx+1Ch]
        0x41,0xb8,0x01,0x00,0x00,0x00,   // mov r8d,1
        0x48,0x8b,0xce,                  // mov rcx,rsi
        0xe8,0x7e,0x11,0x00,0x00         // call Chart::requestToChartChunk
    };
    if (memcmp((const void *)loop, expect_loop, sizeof(expect_loop)) != 0) return;

    uint8_t *submit_stub = fa_alloc_exec_page(loop, 4096);
    if (!submit_stub) return;
    size_t o = 0;
    submit_stub[o++] = 0x48; submit_stub[o++] = 0x89; submit_stub[o++] = 0xf1; // mov rcx, rsi (chart)
    submit_stub[o++] = 0x48; submit_stub[o++] = 0x89; submit_stub[o++] = 0xda; // mov rdx, rbx (tree node)
    submit_stub[o++] = 0x48; submit_stub[o++] = 0xb8;
    uint64_t fn = (uint64_t)(uintptr_t)chart_submit_batch;
    memcpy(submit_stub + o, &fn, 8); o += 8;
    submit_stub[o++] = 0xff; submit_stub[o++] = 0xd0; // call rax
    FaPatch back = fa_jump_patch((uintptr_t)(submit_stub + o), exit_addr);
    memcpy(submit_stub + o, back.bytes, back.size);
    if (!fa_seal_code(submit_stub, 4096)) {
        VirtualFree(submit_stub, 0, MEM_RELEASE);
        return;
    }

    static const uint8_t args[] = {
        0x4c,0x89,0xf9,      // rcx = r15 (chart)
        0x48,0x8b,0x55,0x68, // rdx = surface
        0x4d,0x89,0xf0,      // r8 = r14 (map node)
        0x41,0x89,0xf1       // r9d = esi (index)
    };
    uint8_t *drain_stub = fa_inside_bridge(drain, 16, args, sizeof(args), (uintptr_t)chart_drain,
                                           NULL, 0, 0);
    if (!drain_stub) {
        VirtualFree(submit_stub, 0, MEM_RELEASE);
        return;
    }
    FaPatch patches[2] = {
        fa_jump_patch(loop, (uintptr_t)submit_stub),
        fa_jump_patch(drain, (uintptr_t)drain_stub)
    };
    if (fa_apply_patches(patches, 2)) {
        chart_batch_active = 1;
        return;
    }
    VirtualFree(drain_stub, 0, MEM_RELEASE);
    VirtualFree(submit_stub, 0, MEM_RELEASE);
}
