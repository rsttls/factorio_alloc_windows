// Cache byte-identical slot queries only during one OrbitalLogistics::update.
enum { ORBIT_RECORDS = 640, ORBIT_BUCKETS = 16 };
typedef struct {
    const void *point;
    size_t bytes[3];
    uint32_t slots;
    uint8_t records[ORBIT_RECORDS * 8];
} OrbitEntry;
typedef uint32_t (*OrbitCount)(const uint8_t *, const uintptr_t *);
static OrbitCount orbit_native;
static int cfg_orbit_slots, orbit_active;
static struct {
    uint32_t updates, hits, misses, bypass, checks, mismatch;
} orbit_stats;
#define ORBIT_INC(field) fa_atomic_fetch_add_u32(&orbit_stats.field, 1)

// An update has a fixed item prototype table. Expire every entry before
// each update, even on reload at the same tick with reused addresses.
// Only one thread may own scratch. Other threads use native counts.
// No allocation, stack-sized copies or waiting in the hook.
// The error of a script in an event of the update leaves it past orbit_leave.
// An update never runs inside of another one, so the next one starts over.
static OrbitEntry orbit_cache[ORBIT_BUCKETS][2];
static volatile int32_t orbit_busy;
static FA_TLS int orbit_owner;
#ifdef FA_TLS_GET
#define orbit_owner FA_TLS_GET(orbit_owner)
#endif

static void orbit_enter(void) {
    if (!orbit_owner && !fa_atomic_cas_i32(&orbit_busy, 0, 1)) return;
    orbit_owner = 1;
    for (unsigned i = 0; i < ORBIT_BUCKETS; ++i) {
        orbit_cache[i][0].point = NULL;
        orbit_cache[i][1].point = NULL;
    }
    if (FA_STATS_DETAIL) ORBIT_INC(updates);
}

static void orbit_leave(void) {
    if (!orbit_owner) return;
    orbit_owner = 0;
    fa_atomic_store_i32(&orbit_busy, 0);
}

static uint32_t orbit_count(const uint8_t *point, const uintptr_t *items) {
    if (!orbit_owner) return orbit_native(point, items);
    uintptr_t ranges[3][2];
    memcpy(ranges[0], point + 0x190, 16);
    memcpy(ranges[1], point + 0x1a8, 16);
    memcpy(ranges[2], items, 16);
    size_t bytes[3], total = 0;
    for (unsigned i = 0; i < 3; ++i) {
        size_t n = ranges[i][1] - ranges[i][0];
        if (n > ORBIT_RECORDS * 8 - total || n % 8) goto bypass;
        bytes[i] = n;
        total += n;
    }
    if (total < 8 * 8) goto bypass;

    uintptr_t key = (uintptr_t)point;
    unsigned bucket = ((key >> 6) ^ (key >> 13)) % ORBIT_BUCKETS;
    OrbitEntry *entry = &orbit_cache[bucket][bytes[2] != 0];
    if (entry->point == point && !memcmp(entry->bytes, bytes, sizeof(bytes))) {
        size_t offset = 0;
        for (unsigned i = 0; i < 3; ++i) {
            if (bytes[i] && memcmp(entry->records + offset, (const void *)ranges[i][0], bytes[i]))
                goto miss;
            offset += bytes[i];
        }
        if (FA_STATS_DETAIL) ORBIT_INC(hits);
        if (cfg_orbit_slots == 1) return entry->slots;
        uint32_t actual = orbit_native(point, items);
        ORBIT_INC(checks);
        if (actual != entry->slots) ORBIT_INC(mismatch);
        return actual;
    }
miss:
    if (FA_STATS_DETAIL) ORBIT_INC(misses);
    entry->slots = orbit_native(point, items);
    entry->point = point;
    memcpy(entry->bytes, bytes, sizeof(bytes));
    size_t offset = 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (bytes[i]) memcpy(entry->records + offset, (const void *)ranges[i][0], bytes[i]);
        offset += bytes[i];
    }
    return entry->slots;
bypass:
    if (FA_STATS_DETAIL) ORBIT_INC(bypass);
    return orbit_native(point, items);
}
#undef ORBIT_INC
static void (*orbit_update_native)(void *);

static void orbit_update(void *manager) {
    orbit_enter();
    orbit_update_native(manager);
    orbit_leave();
}

// The game is linked with LTCG, so a caller may rely on a register which the function
// it calls does not touch. LogisticButton::addOrbitalRequestInfo keeps a zero in XMM0
static size_t orbit_entry_code(uintptr_t count, uint8_t code[40]) {
    memcpy(code, "\x48\x83\xec\x38\x0f\x29\x44\x24\x20\x48\xb8", 11); // sub rsp, 56; movaps [rsp+32], xmm0; mov rax, count
    memcpy(code + 11, &count, 8);
    memcpy(code + 19, "\xff\xd0\x0f\x28\x44\x24\x20\x48\x83\xc4\x38\xc3", 12); // call rax; movaps xmm0, [rsp+32]; add rsp, 56; ret
    return 31;
}

static int orbit_install(void) {
    int steam = fa_2128 == FA_2128_STEAM;
    uintptr_t update = exe_base + (steam ? 0xfe14f0 : 0xfe7630);
    uintptr_t count = exe_base + (steam ? 0x10055c0 : 0x100b700);
    orbit_update_native = (void (*)(void *))fa_build_trampoline(update, 0x366);
    orbit_native = (OrbitCount)fa_build_trampoline(count, 0x322);
    uint8_t *entry = fa_alloc_exec_page(count, 4096);
    FaPatch patches[] = {
        fa_jump_patch(update, (uintptr_t)orbit_update),
        fa_jump_patch(count, (uintptr_t)entry)
    };
    if (entry) orbit_entry_code((uintptr_t)orbit_count, entry);
    if (orbit_update_native && orbit_native && entry && fa_seal_code(entry, 4096) && fa_apply_patches(patches, 2)) return 1;
    if (entry) VirtualFree(entry, 0, MEM_RELEASE);
    if (orbit_update_native) VirtualFree((void *)(uintptr_t)orbit_update_native, 0, MEM_RELEASE);
    if (orbit_native) VirtualFree((void *)(uintptr_t)orbit_native, 0, MEM_RELEASE);
    return 0;
}
