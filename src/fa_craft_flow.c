// FA_CRAFT_FLOW. Both ItemStack::remove and ProductionHelper::giveProducts
// look up the double for (item, quality) in a sorted FlatMap. Let the caller
// perform every original addition, even on consecutive crafts in one tick.
static int cfg_craft_flow, craft_flow_active;
static struct { uint32_t hits, misses, checks, mism; } cflow_stats;
static FA_ALIGNED(64) uint16_t cflow_hints[4096];
typedef uint8_t *(*CraftFlowLookup)(uint8_t *map, const uint8_t *key);
static CraftFlowLookup cflow_native;

#define CFLOW_INC(f) fa_atomic_fetch_add_u32(&cflow_stats.f, 1)

FA_INLINE uint8_t *cflow_lookup(
        uint8_t *map, const uint8_t *key, int shadow, int stats) {
    // IDWithQuality has one padding byte. The native comparator uses only
    // the 16-bit item and the 8-bit quality. Each pair spans 16 bytes.
    uint32_t id = (uint16_t)fa_read_u32(key), q = key[2];
    unsigned bucket = (id ^ (q * 4051U) ^ ((uintptr_t)map >> 3)) & 4095U;
    uint16_t *hint = &cflow_hints[bucket];
    size_t off = 16U * fa_atomic_load_u16(hint);
    uintptr_t begin = fa_read_u64(map), end = fa_read_u64(map + 8);
    uintptr_t predicted = 0;
    // Never retain an iterator. Erasure, insertion, a new surface, address
    // reuse or an unrelated thread can at worst give us the wrong index.
    if (end > begin && end - begin >= off + 16U &&
        (fa_read_u32((const uint8_t *)(begin + off)) & 0x00ffffffU) == (id | (q << 16))) {
        if (stats) CFLOW_INC(hits);
        predicted = begin + off + 8U;
        if (!shadow) return (uint8_t *)predicted;
    } else if (stats) {
        CFLOW_INC(misses);
    }

    // Only Factorio inserts. Re-read the vector AFTER a possible allocation.
    uint8_t *value = cflow_native(map, key);
    if (shadow && predicted) {
        CFLOW_INC(checks);
        if (predicted != (uintptr_t)value) CFLOW_INC(mism);
    }
    uintptr_t delta = (uintptr_t)value - fa_read_u64(map) - 8U;
    if (delta / 16U <= UINT16_MAX)
        fa_atomic_store_u16(hint, (uint16_t)(delta / 16U));
    return value;
}
#undef CFLOW_INC

static uint8_t *cflow_live(uint8_t *map, const uint8_t *key) {
    return cflow_lookup(map, key, 0, 0);
}
static uint8_t *cflow_count(uint8_t *map, const uint8_t *key) {
    return cflow_lookup(map, key, 0, 1);
}
static uint8_t *cflow_shadow(uint8_t *map, const uint8_t *key) {
    return cflow_lookup(map, key, 1, 1);
}

// MSVC emits a shared operator[] for the sorted 16-byte pairs.
static int fa_craft_flow_install(void) {
    uintptr_t fn = exe_base + (fa_2128 == FA_2128_STEAM ? 0x175af30 : 0x175d7d0);
    cflow_native = (CraftFlowLookup)fa_build_trampoline(fn, 0x9d);
    if (!cflow_native) return 0;
    CraftFlowLookup lookup = cfg_craft_flow == 2 ? cflow_shadow :
                             FA_STATS_DETAIL ? cflow_count : cflow_live;
    if (fa_patch_entry_jmp(fn, (void *)(uintptr_t)lookup)) return 1;
    VirtualFree((void *)(uintptr_t)cflow_native, 0, MEM_RELEASE);
    cflow_native = NULL;
    return 0;
}
