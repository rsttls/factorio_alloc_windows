// EntityOrderList::update starts on the main thread with its lists quiescent.
// Use the Win64 PDB layouts for inline inventories and the MSVC new[] cookie.
static void *repack_seen[64];
static unsigned repack_count;
static void (*repack_native)(uint8_t *, uint8_t, void **);
static void repack_inventory(uint8_t *inv, uint16_t *arenas_by_class) {
    uint8_t *data = *(uint8_t **)(inv + 8);
    unsigned cap = fa_read_u16(inv + 0x12);
    if (!data || !cap || cap > 512 || fa_read_u16(inv + 0x10) > cap) return;
    uint8_t *raw = data - 8;
    size_t bytes = 8 + cap * 24, usable;
    if ((uintptr_t)raw - (uintptr_t)pool_base >= pool_size ||
        !try_query_usable_size(raw, &usable) || usable < bytes || fa_read_u64(raw) != cap) return;
    for (unsigned j = 0; j < cap; ++j) {
        const uint8_t *stack = data + j * 24;
        uintptr_t owner = fa_read_u64(stack + 16);
        if (fa_read_u64(stack + 8) || (owner && owner != (uintptr_t)inv)) return;
    }
    int cls = pick_base_class(bytes);
    if (cls < 0) return;
    uint16_t aid = arenas_by_class[cls];
    if (aid == 0xffffU) {
        if (!fa_lock(&pc_lock)) return;
        if (next_arena < MAX_ARENAS - 128) {
            aid = next_arena;
            init_arena(aid, (uint8_t)cls, class_slots[cls], 0, 0);
            fa_atomic_store_u16(&next_arena, (uint16_t)(aid + 1));
            arenas_by_class[cls] = aid;
        }
        fa_unlock(&pc_lock);
        if (aid == 0xffffU) return;
    }
    uint8_t *copy = (uint8_t *)arena_alloc(aid, bytes, 0);
    if (!copy) return;
    memcpy(copy, raw, bytes);
    *(uint8_t **)(inv + 8) = copy + 8;
    try_dispatch_free(raw);
    repack_moved++;
    repack_bytes += bytes;
}

static void repack_walk(uint8_t *lists) {
    static const struct { unsigned list, count, field[4]; } layouts[] = {
        {5, 4, {0x148, 0x170, 0x198, 0x1c8}}, // AssemblingMachine
        {6, 3, {0x130, 0x158, 0x180}},        // AgriculturalTower
        {8, 4, {0x148, 0x170, 0x198, 0x1c8}}, // Furnace
        {9, 2, {0x1d8, 0x250}},               // MiningDrill
        {20, 3, {0x120, 0x148, 0x178}},       // Lab
        {63, 1, {0xd8}}                       // AsteroidCollector
    };
    for (unsigned i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        uint8_t *sent = lists + layouts[i].list * 0x60;
        unsigned fields = layouts[i].count;
        unsigned stride = cfg_repack == 2 ? 1 : fields;
        for (unsigned start = 0; start < fields; start += stride) {
            uint16_t by_class[MAX_CLASSES];
            memset(by_class, 0xff, sizeof(by_class));
            for (uint8_t *p = *(uint8_t **)sent; p && p != sent; p = *(uint8_t **)p) {
                for (unsigned j = start; j < start + stride; ++j)
                    repack_inventory(p - 0xb8 + layouts[i].field[j], by_class);
            }
        }
    }
}

static void repack_update(uint8_t *lists, uint8_t flags, void **it) {
    unsigned i = 0;
    while (i < repack_count && repack_seen[i] != lists) ++i;
    if (i == repack_count && i < 64) {
        repack_seen[repack_count++] = lists;
        repack_walk(lists);
    }
    repack_native(lists, flags, it);
}

static int repack_install(void) {
    uintptr_t fn = exe_base + (fa_2128 == FA_2128_STEAM ? 0x156c070 : 0x156f280);
    repack_native = (void (*)(uint8_t *, uint8_t, void **))fa_build_trampoline(fn, 0x275d);
    if (!repack_native) return 0;
    if (fa_patch_entry_jmp(fn, (void *)(uintptr_t)repack_update)) return 1;
    VirtualFree((void *)(uintptr_t)repack_native, 0, MEM_RELEASE);
    return 0;
}
