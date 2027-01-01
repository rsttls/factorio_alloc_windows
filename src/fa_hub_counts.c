// ============================================================================
// Item totals of a space platform hub (FA_HUB_COUNTS), Win64 2.1.28
//
// Wait conditions, circuit conditions and orbital logistics ask for the totals of
// everything in a hub. Entity::sumCounts walks all slots of its inventories for
// that, thousands of them on large platforms, for a handful of different items.
// The requester of the hub keeps the same totals for the main inventory already,
// updated on every transfer. Take those and count only the trash slots.
//
// The requester retains old keys at zero. Omit them only when the main
// inventory cannot hold enough of that item for a uint32_t sum to wrap.
//
// Modes: 0 = off, 1 = live, 2 = shadow, the native walk is compared
// ============================================================================
enum {
    HBC_GET_INVENTORY = 0x358,               // Entity vtable slot
    HBC_MAIN = 0xb8, HBC_TRASH = 0xe0,       // SpacePlatformHub: its two inventories
    HBC_REQUESTER = 0x1b8,                   // SpacePlatformHub: requester logistic point
    HBC_SLOTS = 0x8, HBC_SIZE = 0x10,        // Inventory
    HBC_STACK_SIZE = 0x3e4,                  // ItemPrototype
    HBC_OWNER = 0x48, HBC_READS = 0x118,     // LogisticPoint: entity, inventories it reads
    HBC_CURSOR = 0x130, HBC_MODE = 0x170, HBC_COUNTS = 0x1a8,
    HBC_MODE_REQUESTER = 3,
    HBC_PROTOTYPE = 0x48, HBC_FIXED = 0x329  // Entity: prototype, its flag not-deconstructable (0x20)
};
typedef struct { uint16_t item; uint8_t quality, pad; uint32_t count; } FaHbcPair;
typedef struct { FaHbcPair *first, *last, *end; } FaHbcMap;
typedef void (*FaHbcSum)(const uint8_t *entity, FaHbcMap *map, uint32_t external);

static int cfg_hub_counts, hub_counts_active;
static FaHbcSum  hbc_native;
static void      (*hbc_sum_slots)(const uint8_t *inventory, FaHbcMap *map);
static uint32_t *(*hbc_subscript)(FaHbcMap *map, const FaHbcPair *key);
static uintptr_t hbc_get_inventory;
static struct { unsigned long hubs, others, slots, checks, mism; } hbc_stats;

// The totals the requester of this hub keeps, or NULL if they may not be used
static inline const FaHbcMap *hbc_totals(const uint8_t *hub) {
    if (*(const uintptr_t *)(*(const uint8_t *const *)hub + HBC_GET_INVENTORY) != hbc_get_inventory) return NULL;
    const uint8_t *req = *(const uint8_t *const *)(hub + HBC_REQUESTER);
    // The game leaves the totals alone while the owner is marked for deconstruction and
    // does not count again when that is cancelled. Hubs cannot be marked, unless a mod
    // takes away their flag
    if (!((*(const uint8_t *const *)(hub + HBC_PROTOTYPE))[HBC_FIXED] & 0x20U)) return NULL;
    if (!req || req[HBC_MODE] != HBC_MODE_REQUESTER || (hub[0x6f] & 0x40U) ||
        *(const uint8_t *const *)(req + HBC_OWNER) != hub || *(const void *const *)(req + HBC_CURSOR)) return NULL;
    const uint8_t *const *reads = *(const uint8_t *const *const *)(req + HBC_READS);
    const uint8_t *const *reads_end = *(const uint8_t *const *const *)(req + HBC_READS + 8);
    if (!reads || reads_end != reads + 1 || *reads != hub + HBC_MAIN) return NULL;
    // Native sumCounts inserts a key even if its count wraps to zero. Check
    // before writing the destination so an ambiguous key can fall back cleanly.
    const FaHbcMap *totals = (const FaHbcMap *)(req + HBC_COUNTS);
    uint16_t slots = *(const uint16_t *)(hub + HBC_MAIN + HBC_SIZE);
    for (const FaHbcPair *p = totals->first; p != totals->last; p++) {
        if (p->count) continue;
        const uint8_t *vec = fa_item_index();
        if (!p->item) return NULL;
        uintptr_t first = fa_read_u64(vec), end = fa_read_u64(vec + 8);
        if (!first || end <= first || p->item >= (end - first) / 8U) return NULL;
        const uint8_t *proto = (const uint8_t *)fa_read_u64((const uint8_t *)first + 8U * p->item);
        if (!proto) return NULL;
        uint32_t limit = fa_read_u32(proto + HBC_STACK_SIZE);
        if (!limit || (uint64_t)slots * limit > UINT32_MAX) return NULL;
    }
    return totals;
}

static void hbc_fill(const uint8_t *hub, const FaHbcMap *totals, FaHbcMap *map, uint32_t external) {
    for (const FaHbcPair *p = totals->first; p != totals->last; p++) {
        if (!p->count) continue;
        if (map->last != map->end) *map->last++ = (FaHbcPair){ p->item, p->quality, 0U, p->count };
        else *hbc_subscript(map, p) = p->count; // the game's own growth
    }
    if (external) {
        const uint8_t *trash = hub + HBC_TRASH;
        hbc_sum_slots(trash, map);
    }
}

static void hub_counts_sum(const uint8_t *entity, FaHbcMap *map, uint32_t external) {
    external &= 1U;
    const FaHbcMap *totals = map->first == map->last ? hbc_totals(entity) : NULL;
    if (!totals) {
        hbc_stats.others++;
        hbc_native(entity, map, external);
        return;
    }
    hbc_stats.hubs++;
    hbc_stats.slots += *(const uint16_t *)(entity + HBC_MAIN + HBC_SIZE);
    if (cfg_hub_counts == 2) {
        FaHbcPair room[4096];
        FaHbcMap mine = { room, room, room + 4096 };
        hbc_native(entity, map, external);
        if ((size_t)(totals->last - totals->first) + *(const uint16_t *)(entity + HBC_TRASH + HBC_SIZE) > 4096U) return;
        hbc_fill(entity, totals, &mine, external);
        size_t n = (size_t)(map->last - map->first);
        int same = n == (size_t)(mine.last - mine.first);
        for (size_t i = 0; same && i < n; i++) {
            same = map->first[i].item == room[i].item && map->first[i].quality == room[i].quality &&
                   map->first[i].count == room[i].count;
        }
        hbc_stats.checks++;
        hbc_stats.mism += !same;
        return;
    }
    hbc_fill(entity, totals, map, external);
}

static int hub_counts_install(void) {
    int steam = fa_2128 == FA_2128_STEAM;
    uintptr_t fn = exe_base + (steam ? 0x41f500 : 0x423ff0);
    hbc_get_inventory = exe_base + (steam ? 0x572330 : 0x576e20);
    hbc_sum_slots = (void (*)(const uint8_t *, FaHbcMap *))
        (exe_base + (steam ? 0xbcdbe0 : 0xbd5340));
    hbc_subscript = (uint32_t *(*)(FaHbcMap *, const FaHbcPair *))
        (exe_base + (steam ? 0x15a7ef0 : 0x15aad60));
    hbc_native = (FaHbcSum)fa_build_trampoline(fn, 0x11e);
    if (!hbc_native) return 0;
    if (fa_patch_entry_jmp(fn, (void *)(uintptr_t)hub_counts_sum)) return 1;
    VirtualFree((void *)(uintptr_t)hbc_native, 0, MEM_RELEASE);
    return 0;
}
