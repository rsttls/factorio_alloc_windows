// FA_CRAFT_ITEMS. Shorten the read-only ProductionHelper checks between
// crafts. Never retain their answers across mutations, even within a tick.
static int cfg_craft_items, craft_items_active;
enum { CI_NATIVE = 0, CI_OK = 1, CI_OUTPUT_FULL = 6, CI_MISSING = 8 };
typedef uint8_t (*CraftTakeFn)(const uint8_t *, const void *, const uint8_t *, uint32_t);
typedef uint8_t (*CraftGiveFn)(const uint8_t *, const uint8_t *, const uint8_t *);
static CraftTakeFn citems_orig_take;
static CraftGiveFn citems_orig_give;
static struct { uint32_t take, give, missing, full, fallback, checks, mism; } citems_stats;
#define CI_INC(k) fa_atomic_fetch_add_u32(&citems_stats.k, 1)

// Native takes the minimum of the low 16 bits of each count using
// unsigned 16-bit comparisons. Do not iterate the vector's full capacity.
static inline unsigned ci_slots(const uint8_t *count, const uint8_t *size) {
    unsigned n = fa_read_u16(count), slots = fa_read_u16(size);
    return n < slots ? n : slots;
}

FA_INLINE uint8_t ci_take(
        const uint8_t *inv, const void *fluids, const uint8_t *rec, uint8_t quality) {
    if (fluids && fa_read_u64(rec + 0x200) != fa_read_u64(rec + 0x208)) return CI_NATIVE;
    uintptr_t begin = fa_read_u64(rec + 0x1e8), end = fa_read_u64(rec + 0x1f0);
    if (begin == end) return CI_OK;
    unsigned n = ci_slots(rec + 0x390, inv + 0x10);
    if (end < begin || end - begin < n * 0x48U) return CI_NATIVE;
    const uint8_t *stack = (const uint8_t *)fa_read_u64(inv + 8);
    const uint8_t *in = (const uint8_t *)begin;
    for (unsigned i = 0; i < n; ++i, in += 0x48, stack += 24) {
        if (fa_read_u16(stack + 4) != fa_read_u16(in + 8) ||
            fa_read_u32(stack) < fa_read_u16(in + 0x18)) return CI_MISSING;
        // A nonzero quality change or quality minimum walks prototype chains.
        if (in[0x40] || in[0x20]) return CI_NATIVE;
        if (stack[6] != quality) return CI_MISSING;
    }
    return CI_OK;
}

FA_INLINE uint8_t ci_give(
        const uint8_t *m, const uint8_t *rec, const uint8_t *params) {
    if (fa_read_u64(rec + 0x248) != fa_read_u64(rec + 0x250)) return CI_NATIVE;
    uintptr_t begin = fa_read_u64(rec + 0x230), end = fa_read_u64(rec + 0x238);
    if (begin == end) return CI_OK;
    unsigned n = ci_slots(rec + 0x388, m + 0x180);
    if (end < begin || end - begin < n * 0x78U) return CI_NATIVE;
    const uint8_t *stack = (const uint8_t *)fa_read_u64(m + 0x178);
    const uint8_t *out = (const uint8_t *)begin;
    for (unsigned i = 0; i < n; ++i, out += 0x78, stack += 24) {
        uint16_t id = fa_read_u16(stack + 4);
        // Empty slots succeed before productQualityToGive or any spoil checks.
        if (!id) continue;
        if (out[0x50] || out[0x70] || fa_read_u64(stack + 8)) return CI_NATIVE;
        uint16_t product = fa_read_u16(out + 0x28);
        const uint8_t *vec = fa_item_index();
        uintptr_t items = fa_read_u64(vec), limit = fa_read_u64(vec + 8);
        if (!product || !items || limit <= items || product >= (limit - items) / 8U)
            return CI_NATIVE;
        const uint8_t *proto = (const uint8_t *)fa_read_u64((const uint8_t *)items + 8U * product);
        if (!proto || fa_read_u64(proto + 0x3e8)) return CI_NATIVE;
        // With no change or clamp the quality has already been selected.
        if (id != product || stack[6] != params[out[0x71] != 0]) return CI_OUTPUT_FULL;
        unsigned count = fa_read_u16(out + 0x3a) + (*(const float *)(out + 0x40) != 0.0f);
        unsigned size = stack[7] == 0xff ? fa_read_u32(proto + 0x3e4) : stack[7];
        // Preserve the game's unsigned addition and oversized single-product rule.
        if (fa_read_u32(stack) + count > (size > count ? size : count)) return CI_OUTPUT_FULL;
    }
    return CI_OK;
}

static inline void ci_record(uint8_t answer, int output) {
    if (!answer) { CI_INC(fallback); return; }
    if (output) CI_INC(give);
    else CI_INC(take);
    if (answer == CI_MISSING) CI_INC(missing);
    if (answer == CI_OUTPUT_FULL) CI_INC(full);
}

static inline uint8_t ci_compare(uint8_t answer, uint8_t native) {
    if (answer) {
        CI_INC(checks);
        if (answer != native) CI_INC(mism);
    }
    return native;
}

static uint8_t citems_take(const uint8_t *inv, const void *fluids,
                           const uint8_t *rec, uint32_t q) {
    uint8_t answer = ci_take(inv, fluids, rec, (uint8_t)q);
    return answer ? answer : citems_orig_take(inv, fluids, rec, q);
}

static uint8_t citems_give(const uint8_t *m, const uint8_t *rec, const uint8_t *params) {
    uint8_t answer = ci_give(m, rec, params);
    return answer ? answer : citems_orig_give(m, rec, params);
}

// Keep counter writes and shadow calls out of the live loops. In particular
// the normal success path does not need to spill arguments for a second call.
static uint8_t citems_diag_take(const uint8_t *inv, const void *fluids,
                                const uint8_t *rec, uint32_t q) {
    uint8_t answer = ci_take(inv, fluids, rec, (uint8_t)q);
    ci_record(answer, 0);
    if (cfg_craft_items == 2) return ci_compare(answer, citems_orig_take(inv, fluids, rec, q));
    return answer ? answer : citems_orig_take(inv, fluids, rec, q);
}

static uint8_t citems_diag_give(const uint8_t *m, const uint8_t *rec, const uint8_t *params) {
    uint8_t answer = ci_give(m, rec, params);
    ci_record(answer, 1);
    if (cfg_craft_items == 2) return ci_compare(answer, citems_orig_give(m, rec, params));
    return answer ? answer : citems_orig_give(m, rec, params);
}
#undef CI_INC

static int fa_craft_items_install(void) {
    int steam = fa_2128 == FA_2128_STEAM;
    uintptr_t take = exe_base + (steam ? 0xcee160 : 0xcf5850);
    uintptr_t give = exe_base + (steam ? 0xcef300 : 0xcf69f0);
    int diag = cfg_craft_items == 2 || FA_STATS_DETAIL;
    FaPatch patches[] = {
        fa_jump_patch(take, (uintptr_t)(diag ? citems_diag_take : citems_take)),
        fa_jump_patch(give, (uintptr_t)(diag ? citems_diag_give : citems_give))
    };
    citems_orig_take = (CraftTakeFn)fa_build_trampoline(take, 0x1ab);
    citems_orig_give = (CraftGiveFn)fa_build_trampoline(give, 0x1b3);
    if (citems_orig_take && citems_orig_give && fa_apply_patches(patches, 2)) return 1;
    if (citems_orig_take) VirtualFree((void *)(uintptr_t)citems_orig_take, 0, MEM_RELEASE);
    if (citems_orig_give) VirtualFree((void *)(uintptr_t)citems_orig_give, 0, MEM_RELEASE);
    return 0;
}
