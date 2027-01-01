// ============================================================================
// Event-Driven / Dirty-Network ControlBehavior Dispatch (FA_CB_SKIP)
// Win64 2.1.28 port of Linux CSR wake table + parallel combinator drain.
//
// Groups quiet-eligible ControlBehavior objects across 12 classes by their
// connected CircuitNetwork*(s) in a CSR wake table. When a network's
// changed-bitmask (+0x28) is zero, all quiet behaviors on that network are
// skipped BEFORE any worker prefetches or touches them. Idle combinators
// have their energy drained in parallel 256-item chunks.
//
// Modes:
//   0 = off
//   1 = relaxed two-segment (always_items + woken_items, zero merge copy)
//   2 = diagnostic + full-object shadow exactness verifier (runs full vanilla)
//   3 = vanilla-exact merge (sorts woken_orig_idx and merges with always)
// ============================================================================

#define CB_SKIP_MIN_COUNT   64U
#define FA_CB_SKIP_MAX_DIAG 64U
#define FA_CB_SKIP_SLOT_SZ      80U
#define FA_CB_SKIP_STUB_SZ      16384U
#define FA_CB_SKIP_CBM_LOAD_RVA 0x026ad60U
#define FA_CB_SKIP_CBM_LOAD_LEN 0x030fU

enum {
    CB_KIND_INS = 0,
    CB_KIND_DEC,
    CB_KIND_ARI,
    CB_KIND_ASM,
    CB_KIND_AGT,
    CB_KIND_BELT,
    CB_KIND_FUR,
    CB_KIND_AC,
    CB_KIND_LAMP,
    CB_KIND_DRILL,
    CB_KIND_DISP,
    CB_KIND_LOGI,
    CB_KIND_COUNT
};

typedef struct {
    uintptr_t sec_vtable;
    int32_t   delta;
    uint16_t  obj_size;
    uint8_t   valid;
    uint8_t   pad;
} FaCbSkipClassInfo;

typedef struct {
    uint32_t rva;
    uint32_t len;
    uint8_t  required;
} FaCbSkipInvalSpec;

typedef void (WINAPI *cb_prepare_fn)(void *, uint64_t, uint32_t);

typedef struct {
    void          *item;
    const uint8_t *rnet;
    const uint8_t *gnet;
    uint32_t       orig_idx;
    uint32_t       comb_id; // 0 = non-combinator, cid + 1 = combinator index
} CbSkipDual;

typedef struct {
    double *eptr;
    double  usage;
} CbSkipCombEs;

typedef struct {
    void    *item;
    uint32_t orig_idx;
    uint32_t pad;
} CbSkipCombMeta;

typedef struct {
    const uint8_t *net;
    uint32_t       nid;
    uint32_t       count;
} CbSkipHashSlot;

typedef struct {
    uintptr_t fn_addr;
    uint64_t  count;
    uint64_t  cyc;
} CbSkipDiagCls;

typedef struct {
    uint64_t      shadow_checked;
    uint64_t      shadow_mismatch;
    uint32_t      first_mm_kind;
    uint32_t      first_mm_off;
    uint32_t      first_mm_mt;
    uint32_t      cls_count;
    uint64_t      total_always_cyc;
    uint64_t      total_woken_cyc;
    uint64_t      total_skipped_cyc;
    CbSkipDiagCls cls[FA_CB_SKIP_MAX_DIAG];
} CbSkipWorkerStats;

typedef struct {
    // Atomic dirty flag written by ABI-preserving invalidation stubs
    FA_ALIGNED(64) volatile int32_t dirty;
    int       built;
    int       active_tick; // 0=vanilla, 1=2seg, 2=diag shadow, 3=merged

    // Parallel combinator fast-drain cursor (reset each tick in prepare)
    FA_ALIGNED(64) volatile uint64_t comb_drain_idx;

    // Cache identity
    void     *cached_cbm;
    void    **cached_begin;
    void    **cached_end;
    size_t    cached_count;
    uint64_t  last_tick;
    uint32_t  settle_count;
    uint32_t  settle_retries;
    uint64_t  settle_max_tick;

    // Raw VirtualAlloc slab (never hooked heap)
    uint8_t  *slab;
    size_t    slab_cap;

    // Index arrays (slice into slab)
    void          **always_items;
    uint32_t       *always_orig_idx;
    uint32_t        n_always;

    CbSkipDual     *dual_items;
    uint32_t        n_dual;

    const uint8_t **net_ptrs;
    uint32_t       *net_off;
    uint8_t        *net_has_comb;
    uint32_t        n_nets;

    void          **csr_items;
    uint32_t       *csr_orig_idx;
    uint32_t       *csr_comb_id;
    uint32_t        n_csr;

    CbSkipCombMeta *comb_meta;
    CbSkipCombEs   *comb_es;
    uint32_t       *comb_woken_gen;
    uint32_t       *comb_settle_a;
    uint32_t       *comb_settle_b;
    uint32_t        n_comb;
    uint32_t        comb_gen;
    uint32_t        n_comb_settle;
    uint32_t        comb_settle_buf;

    uint32_t        n_nowire;

    // Per-tick output arrays (slice into slab)
    void          **woken_items;
    uint32_t       *woken_orig_idx;
    uint32_t        n_woken;

    void          **run_items;
    void          **run_ptr;
    uint32_t        n_run;

    uint8_t        *skip_flags; // mode 2 only (0=always, 1=skipped, 2=woken)
    uint8_t        *skip_kind;  // mode 2 only (0..CB_KIND_COUNT-1)

    // Hash table (slice into slab)
    CbSkipHashSlot *ht;
    uint32_t        ht_cap;

    // Stats (prepare thread only)
    uint64_t       *always_bits;
    uint64_t       *woken_bits; // all zero between ticks
    uint64_t        stat_prep_ticks;
    uint64_t        stat_prep_fallback;
    uint64_t        stat_prep_mismatch;
    uint64_t stat_ticks;
    uint64_t stat_rebuilds;
    uint64_t stat_total_items;
    uint64_t stat_always_items;
    uint64_t stat_woken_items;
    uint64_t stat_skipped_items;
    uint64_t stat_active_nets;
    uint64_t stat_total_nets;
    uint64_t stat_nowire_items;
    uint64_t stat_comb_drained;
    uint64_t stat_comb_settle_wakes;
    uint64_t stat_elig_by_kind[CB_KIND_COUNT];
    uint64_t stat_rej[12];
    uint64_t stat_ins_flg_logi;
    uint64_t stat_ins_flg_hand;
    uint64_t stat_ins_flg_other;
} CbSkipState;

static int               cfg_cb_prep;
static int               cfg_cb_skip;
static int               cb_skip_active;
static CbSkipState       cb_skip;
static FA_ALIGNED(64) CbSkipWorkerStats cb_skip_wstats[64];
static cb_prepare_fn     orig_cbm_prepare;

static struct {
    FaCbSkipClassInfo classes[CB_KIND_COUNT];
    uintptr_t         elec_es_vtable;
    uintptr_t         void_es_vtable;
    uint32_t          inval_count;
    uint32_t          inval_installed;
    uint32_t          inval_failed;
    int               es_valid;
    int               valid;
    int               fail_step;
} fa_cb_skip;

// Verified Win64 2.1.28 secondary vtables, receiver deltas, and PDB sizes
static void cb_skip_init_classes_2128(void) {
    static const struct {
        uint8_t  kind;
        uint32_t vt_sa;
        uint32_t vt_st;
        int32_t  delta;
        uint16_t obj_size;
    } tbl[CB_KIND_COUNT] = {
        { CB_KIND_INS,   0x203c6c0U, 0x2036d20U, -0x208, 584U },
        { CB_KIND_DEC,   0x223a210U, 0x223cdb8U, -0x18,  856U },
        { CB_KIND_ARI,   0x21bafa8U, 0x21be6d0U, -0x18,  800U },
        { CB_KIND_ASM,   0x220af28U, 0x220dd48U, -0x208, 672U },
        { CB_KIND_AGT,   0x224c2a8U, 0x224ecf0U, -0x208, 624U },
        { CB_KIND_BELT,  0x204e608U, 0x2048f98U, -0x208, 584U },
        { CB_KIND_FUR,   0x21e2360U, 0x21e5880U, -0x208, 616U },
        { CB_KIND_AC,    0x22544c0U, 0x2256868U, -0x208, 592U },
        { CB_KIND_LAMP,  0x213c3f8U, 0x213c698U, -0x208, 592U },
        { CB_KIND_DRILL, 0x225e158U, 0x2260b80U, -0x208, 576U },
        { CB_KIND_DISP,  0x206c2f8U, 0x2066af0U, -0x168, 408U },
        { CB_KIND_LOGI,  0x2051298U, 0x204b998U, -0x178, 432U },
    };
    int steam = (fa_2128 == FA_2128_STEAM);
    memset(&fa_cb_skip, 0, sizeof(fa_cb_skip));
    for (int i = 0; i < CB_KIND_COUNT; i++) {
        FaCbSkipClassInfo *ci = &fa_cb_skip.classes[tbl[i].kind];
        ci->sec_vtable = exe_base + (steam ? tbl[i].vt_st : tbl[i].vt_sa);
        ci->delta      = tbl[i].delta;
        ci->obj_size   = tbl[i].obj_size;
        ci->valid      = 1U;
    }
    fa_cb_skip.elec_es_vtable = exe_base + (steam ? 0x218f5d8U : 0x218ea38U);
    fa_cb_skip.void_es_vtable = exe_base + (steam ? 0x21bb348U : 0x21b7ce8U);
    fa_cb_skip.es_valid       = 1;
}

// Verified Win64 2.1.28 invalidation sites (required entries first; ICF aliases deduplicated at install)
static const FaCbSkipInvalSpec fa_cb_skip_inval_specs[] = {
    // Required topology / active-list mutation hooks (5)
    { 0x026b290U, 0x049U, 1U }, // ControlBehaviorManager::registerActive
    { 0x0267d90U, 0x135U, 1U }, // CircuitConnector::onNetworkConnectionChange
    { 0x0269660U, 0x195U, 1U }, // CircuitNetwork::registerNode
    { 0x1183200U, 0x19aU, 1U }, // CircuitWireConnector::leaveNetwork
    { 0x026a9a0U, 0x0aaU, 1U }, // CircuitNetworkManager::removeEmptyNetworks

    // Core manager / wire / lifecycle hooks
    { 0x026ad60U, 0x30fU, 0U }, // ControlBehaviorManager::load
    { 0x0276b30U, 0x050U, 0U }, // UpdatableControlBehavior::setActive
    { 0x0276a90U, 0x09aU, 0U }, // UpdatableControlBehavior::makeInactive
    { 0x11836d0U, 0x1a7U, 0U }, // CircuitWireConnector::onRealWireAdded
    { 0x1183880U, 0x15fU, 0U }, // CircuitWireConnector::onRealWireRemoved
    { 0x11833a0U, 0x32aU, 0U }, // CircuitWireConnector::propagateNetworkChange
    { 0x1183110U, 0x0eaU, 0U }, // CircuitWireConnector::deallocateNetwork
    { 0x02862b0U, 0x0cbU, 0U }, // ControlBehaviorWithCircuitConnector::setOutputNetworks

    // onDestroy (deduplicated ICF representatives)
    { 0x027ca70U, 0x02bU, 0U }, // AssemblingMachineCB::onDestroy
    { 0x027f9b0U, 0x02bU, 0U }, // AsteroidCollector/Furnace/Inserter/LoaderCB::onDestroy
    { 0x0282890U, 0x045U, 0U }, // Combinator/Container/SpeakerCB::onDestroy
    { 0x028be00U, 0x078U, 0U }, // GenericOnOffCB::onDestroy
    { 0x0294cb0U, 0x07cU, 0U }, // LogisticContainerCB::onDestroy
    { 0x0296540U, 0x062U, 0U }, // MiningDrillCB::onDestroy

    // InserterControlBehavior
    { 0x028df90U, 0x39aU, 0U }, // load
    { 0x028e350U, 0x091U, 0U }, // setup
    { 0x028e710U, 0x030U, 0U }, // setCircuitCondition
    { 0x028e7c0U, 0x0d8U, 0U }, // copySettings
    { 0x028e8a0U, 0x05eU, 0U }, // setCircuitModeOfOperation
    { 0x028e900U, 0x0b2U, 0U }, // setCircuitSetFilters
    { 0x028e9c0U, 0x07bU, 0U }, // setCircuitSetStackSize
    { 0x028ea40U, 0x0dfU, 0U }, // setConnectToLogisticNetwork
    { 0x028eb20U, 0x033U, 0U }, // setCircuitSignal
    { 0x028ecc0U, 0x022U, 0U }, // setBehaviorMode
    { 0x028ed90U, 0x079U, 0U }, // applyBlueprintParameters

    // GenericOnOffControlBehavior
    { 0x028b5b0U, 0x208U, 0U }, // load
    { 0x028b7c0U, 0x0a6U, 0U }, // setup
    { 0x028be80U, 0x196U, 0U }, // setCircuitCondition
    { 0x028c020U, 0x021U, 0U }, // setCircuitModeOfOperation
    { 0x028c3f0U, 0x343U, 0U }, // copySettings
    { 0x028c740U, 0x068U, 0U }, // setConnectToLogisticNetwork
    { 0x028c800U, 0x1f1U, 0U }, // applyBlueprintParameters

    // Lua writers
    { 0x0f904e0U, 0x054U, 0U }, // LuaGenericOnOffCB::luaWriteCircuitEnableDisable
    { 0x0f83420U, 0x04dU, 0U }, // LuaInserterCB::luaWriteCircuitReadHandContents
    { 0x0f914e0U, 0x042U, 0U }, // LuaInserterCB::luaWriteCircuitSetFilters
    { 0x0f915b0U, 0x09eU, 0U }, // LuaInserterCB::luaWriteCircuitReadHandMode
    { 0x0f916d0U, 0x042U, 0U }, // LuaInserterCB::luaWriteCircuitSetStackSize
    { 0x0f91750U, 0x0bdU, 0U }, // LuaInserterCB::luaWriteCircuitStackControlInputSignalID

    // Combinator / Decider / Arithmetic
    { 0x0282800U, 0x088U, 0U }, // CombinatorCB::setup
    { 0x02831b0U, 0x076U, 0U }, // CombinatorCB::copySettings
    { 0x0286a10U, 0x22fU, 0U }, // DeciderCB::load
    { 0x0287a80U, 0x054U, 0U }, // DeciderCB::copySettings
    { 0x0287d60U, 0x17cU, 0U }, // DeciderCB::applyBlueprintParameters
    { 0x0278fd0U, 0x1e2U, 0U }, // ArithmeticCB::load
    { 0x027a3a0U, 0x054U, 0U }, // ArithmeticCB::copySettings
    { 0x027a440U, 0x0d7U, 0U }, // ArithmeticCB::applyBlueprintParameters

    // AssemblingMachine
    { 0x027bd80U, 0x763U, 0U }, // load
    { 0x027c520U, 0x0a4U, 0U }, // setup
    { 0x027caa0U, 0x0d0U, 0U }, // setCircuitModeOfOperation
    { 0x027cc60U, 0x076U, 0U }, // setReadIngredients
    { 0x027cd60U, 0x059U, 0U }, // setCircuitSignal
    { 0x027cfc0U, 0x36aU, 0U }, // copySettings
    { 0x027e940U, 0x0c0U, 0U }, // applyBlueprintParameters
    { 0x027a950U, 0x0bcU, 0U }, // Asm/Fur/BeltCB::setConnectToLogisticNetwork

    // AgriculturalTower
    { 0x0277e50U, 0x2b0U, 0U }, // load
    { 0x02781d0U, 0x217U, 0U }, // copySettings
    { 0x0278470U, 0x21bU, 0U }, // applyBlueprintParameters
    { 0x0278830U, 0x062U, 0U }, // Agt/FurCB::setup
    { 0x02788a0U, 0x0bbU, 0U }, // setConnectToLogisticNetwork
    { 0x0278990U, 0x076U, 0U }, // setCircuitModeOfOperation
    { 0x0278a10U, 0x182U, 0U }, // setCircuitCondition

    // TransportBelt
    { 0x02abc80U, 0x103U, 0U }, // load
    { 0x02abd90U, 0x150U, 0U }, // setup
    { 0x02acba0U, 0x0bfU, 0U }, // copySettings
    { 0x02acd30U, 0x076U, 0U }, // setCircuitModeOfOperation
    { 0x02acee0U, 0x04fU, 0U }, // setBehaviorMode

    // Furnace
    { 0x0289b40U, 0x689U, 0U }, // load
    { 0x028a4b0U, 0x0c0U, 0U }, // setCircuitModeOfOperation
    { 0x028a5d0U, 0x076U, 0U }, // setReadIngredients
    { 0x028a650U, 0x059U, 0U }, // setCircuitSignal
    { 0x028a880U, 0x306U, 0U }, // copySettings
    { 0x028ac80U, 0x0c0U, 0U }, // applyBlueprintParameters

    // AsteroidCollector
    { 0x027f300U, 0x0e2U, 0U }, // load
    { 0x027f530U, 0x14cU, 0U }, // setup
    { 0x027f6b0U, 0x01bU, 0U }, // setConnectToLogisticNetwork
    { 0x027fa20U, 0x0bbU, 0U }, // copySettings
    { 0x027fae0U, 0x08aU, 0U }, // setCircuitModeOfOperation
    { 0x027fb70U, 0x05eU, 0U }, // setReadContents

    // Lamp
    { 0x0292190U, 0x438U, 0U }, // load
    { 0x0292680U, 0x093U, 0U }, // setup
    { 0x0292a20U, 0x1a5U, 0U }, // copySettings
    { 0x0292bd0U, 0x047U, 0U }, // setCircuitModeOfOperation
    { 0x0292f10U, 0x01bU, 0U }, // setConnectToLogisticNetwork
    { 0x0292f30U, 0x0d1U, 0U }, // setCircuitSignal
    { 0x02930c0U, 0x174U, 0U }, // applyBlueprintParameters
    { 0x0293240U, 0x02fU, 0U }, // setBehaviorMode

    // MiningDrill
    { 0x0296180U, 0x149U, 0U }, // load
    { 0x02962d0U, 0x0b2U, 0U }, // setup
    { 0x02965f0U, 0x09bU, 0U }, // copySettings
    { 0x0296690U, 0x064U, 0U }, // setCircuitModeOfOperation
    { 0x0296700U, 0x01bU, 0U }, // setConnectToLogisticNetwork
    { 0x02972d0U, 0x047U, 0U }, // setBehaviorMode

    // DisplayPanel
    { 0x0288280U, 0x0f4U, 0U }, // load
    { 0x0288380U, 0x0f6U, 0U }, // setup
    { 0x0288520U, 0x061U, 0U }, // copySettings
    { 0x0288760U, 0x031U, 0U }, // applyBlueprintParameters

    // LogisticContainer
    { 0x0294820U, 0x31dU, 0U }, // load
    { 0x0294b40U, 0x161U, 0U }, // setup
    { 0x0294fc0U, 0x03fU, 0U }, // setCircuitModeOfOperation
    { 0x0295000U, 0x00eU, 0U }, // setCircuitCondition
    { 0x0295150U, 0x127U, 0U }, // applyBlueprintParameters
    { 0x0295340U, 0x0ecU, 0U }, // setCircuitEnabled
    { 0x02954f0U, 0x05fU, 0U }, // setSetRequests
    { 0x0295810U, 0x1aeU, 0U }, // copySettings
};

FA_INLINE int cb_skip_empty(const uint8_t *v) {
    return fa_read_u64(v) == fa_read_u64(v + 8);
}

FA_INLINE const uint8_t *cb_skip_ld_ptr(const uint8_t *p) {
    const uint8_t *v;
    memcpy(&v, p, sizeof(v));
    return v;
}

FA_INLINE size_t cb_skip_align_up(size_t x, size_t a) {
    return (x + (a - 1U)) & ~(a - 1U);
}

FA_INLINE uint32_t cb_skip_hash_ptr(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 17;
    x *= 0xed5ad4bbULL;
    x ^= x >> 11;
    x *= 0xac4c1b51ULL;
    x ^= x >> 15;
    return (uint32_t)x;
}

FA_INLINE int cb_skip_lookup_kind(uintptr_t vt) {
    if (FA_LIKELY(vt == fa_cb_skip.classes[CB_KIND_INS].sec_vtable)) return CB_KIND_INS;
    for (int k = 1; k < CB_KIND_COUNT; k++) {
        if (fa_cb_skip.classes[k].valid && vt == fa_cb_skip.classes[k].sec_vtable) {
            return k;
        }
    }
    return -1;
}

FA_INLINE int cb_skip_check_goocb_base(const uint8_t *b, uint64_t map_tick,
                                       int *out_has_wire, int *out_circ_active,
                                       int *out_recent_last, uint64_t *out_last,
                                       int *out_rej) {
    if (b[0x11] != 1U) { if (out_rej) *out_rej = 2; return 0; }
    if (b[0x1c0] > 1U || b[0x200] != 0U || b[0x29] > 1U || b[0x2a] > 1U) {
        if (out_rej) *out_rej = 3;
        return 0;
    }
    int has_wire = !cb_skip_empty(b + 0x98) || !cb_skip_empty(b + 0x120);
    int circ_active = (b[0x1c0] == 1U) && has_wire;
    if (circ_active && b[0x1e1] != 0U) {
        *out_recent_last = 1;
        *out_last = map_tick;
        if (out_rej) *out_rej = 7;
        return 0;
    }
    if (!circ_active) {
        if (b[0x201] != 0U) { if (out_rej) *out_rej = 5; return 0; }
    } else {
        uint8_t c = b[0x1e0];
        if (c > 1U || b[0x201] != (uint8_t)(1U + c)) { if (out_rej) *out_rej = 6; return 0; }
    }
    *out_has_wire = has_wire;
    *out_circ_active = circ_active;
    return 1;
}

FA_INLINE int cb_skip_load_goocb_nets(const uint8_t *b, uint64_t map_tick,
                                      int force_last, int has_wire,
                                      const uint8_t **out_rnet,
                                      const uint8_t **out_gnet,
                                      int *out_recent_last, uint64_t *out_last,
                                      int *out_rej) {
    if (force_last || has_wire) {
        uint64_t last = fa_read_u64(b + 0x160);
        if (map_tick < 2ULL || last >= map_tick - 1ULL) {
            *out_recent_last = 1;
            *out_last = last;
            if (out_rej) *out_rej = 7;
            return 0;
        }
        const uint8_t *rnet = (b[0x29] == 1U) ? cb_skip_ld_ptr(b + 0xb8) : NULL;
        const uint8_t *gnet = (b[0x2a] == 1U) ? cb_skip_ld_ptr(b + 0x140) : NULL;
        if (rnet && gnet && rnet == gnet) gnet = NULL;
        *out_rnet = rnet;
        *out_gnet = gnet;
    }
    return 1;
}

// Returns 1 if quiet-eligible (may be skipped when connected net[0x28]==0).
// Returns 0 if must run every tick (placed in always_items).
FA_INLINE int cb_skip_classify_item(const void *p, uint64_t map_tick,
                                    int *out_kind,
                                    const uint8_t **out_rnet,
                                    const uint8_t **out_gnet,
                                    double **out_eptr,
                                    double *out_usage,
                                    int *out_recent_last,
                                    uint64_t *out_last,
                                    int *out_rej) {
    *out_kind = -1;
    *out_rnet = NULL;
    *out_gnet = NULL;
    if (out_eptr) *out_eptr = NULL;
    if (out_usage) *out_usage = 0.0;
    *out_recent_last = 0;
    *out_last = 0;
    if (out_rej) *out_rej = 0;
    if (!p) { if (out_rej) *out_rej = 1; return 0; }

    int kind = cb_skip_lookup_kind(*(const uintptr_t *)p);
    if (kind < 0) { if (out_rej) *out_rej = 1; return 0; }
    *out_kind = kind;

    const int32_t delta = fa_cb_skip.classes[kind].delta;
    const uint8_t *b = (const uint8_t *)p + delta;

    if (kind == CB_KIND_DEC || kind == CB_KIND_ARI) {
        if (!fa_cb_skip.es_valid || b[0x31] > 1U || b[0x32] > 1U) {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        if (b[0x2b8] != 0U || b[0x2d8] != 0U) {
            *out_recent_last = 1;
            *out_last = map_tick + (uint64_t)b[0x2d8];
            if (out_rej) *out_rej = 7;
            return 0;
        }
        uint64_t last = fa_read_u64(b + 0x168);
        if (map_tick < 2ULL || last >= map_tick - 1ULL) {
            *out_recent_last = 1;
            *out_last = last;
            if (out_rej) *out_rej = 7;
            return 0;
        }
        const uint8_t *ent = cb_skip_ld_ptr(b + 0x8);
        if (!ent) { if (out_rej) *out_rej = 3; return 0; }
        const uint8_t *proto = cb_skip_ld_ptr(ent + 0x48);
        const uint8_t *es    = cb_skip_ld_ptr(ent + 0xb8);
        if (!proto || !es) { if (out_rej) *out_rej = 3; return 0; }
        uintptr_t es_vt = *(const uintptr_t *)es;
        if (es_vt == fa_cb_skip.elec_es_vtable) {
            if (out_eptr) *out_eptr = (double *)(uintptr_t)(es + 0x20);
            if (out_usage) memcpy(out_usage, proto + 0x718, 8);
        } else if (es_vt == fa_cb_skip.void_es_vtable) {
            if (out_eptr) *out_eptr = NULL;
            if (out_usage) *out_usage = 0.0;
        } else {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        const uint8_t *rnet = (b[0x31] == 1U) ? cb_skip_ld_ptr(b + 0xc0) : NULL;
        const uint8_t *gnet = (b[0x32] == 1U) ? cb_skip_ld_ptr(b + 0x148) : NULL;
        if (rnet && gnet && rnet == gnet) gnet = NULL;
        *out_rnet = rnet;
        *out_gnet = gnet;
        return 1;
    }

    if (kind == CB_KIND_DISP) {
        if (b[0x29] > 1U || b[0x2a] > 1U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x190] != 0U) { *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0; }
        return cb_skip_load_goocb_nets(b, map_tick, 1, 1, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    }

    if (kind == CB_KIND_LOGI) {
        if (b[0x29] > 1U || b[0x2a] > 1U) { if (out_rej) *out_rej = 3; return 0; }
        // Win64 LogisticContainerControlBehavior dirty flag is item+0x2e == b+0x1a6
        if (b[0x1a6] != 0U) { *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0; }
        return cb_skip_load_goocb_nets(b, map_tick, 1, 1, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    }

    int has_wire = 0, circ_active = 0;
    if (!cb_skip_check_goocb_base(b, map_tick, &has_wire, &circ_active,
                                  out_recent_last, out_last, out_rej)) {
        return 0;
    }

    switch (kind) {
    case CB_KIND_INS:
        if (b[0x21a] != 0U) {
            if (out_rej) {
                *out_rej = 3;
                cb_skip.stat_ins_flg_hand++;
            }
            return 0;
        }
        if (!cb_skip_empty(b + 0x148) || !cb_skip_empty(b + 0x220)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        if (has_wire && b[0x218] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_ASM:
        if (b[0x220] != 0U || b[0x221] != 0U || b[0x223] != 0U ||
            b[0x224] != 0U || b[0x225] != 0U || b[0x226] != 0U) {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        if (!cb_skip_empty(b + 0x148) || !cb_skip_empty(b + 0x228)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        if (has_wire && b[0x251] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_AGT:
        if (b[0x218] != 0U) { if (out_rej) *out_rej = 3; return 0; }
        if (!cb_skip_empty(b + 0x148) || !cb_skip_empty(b + 0x220)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_BELT:
        if (b[0x218] != 0U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x224] != 0U) {
            *out_recent_last = 1; *out_last = map_tick + (uint64_t)b[0x224]; if (out_rej) *out_rej = 7; return 0;
        }
        if (!cb_skip_empty(b + 0x148) || !cb_skip_empty(b + 0x230)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_FUR:
        if (b[0x218] != 0U || b[0x21a] != 0U || b[0x21b] != 0U ||
            b[0x21c] != 0U || b[0x21d] != 0U) {
            if (out_rej) *out_rej = 3;
            return 0;
        }
        if (!cb_skip_empty(b + 0x148) || !cb_skip_empty(b + 0x220)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_AC:
        if (b[0x219] != 0U) { if (out_rej) *out_rej = 3; return 0; }
        if (!cb_skip_empty(b + 0x148) || !cb_skip_empty(b + 0x238)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        if (has_wire && b[0x21b] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_LAMP:
        if (b[0x218] != 0U) {
            *out_recent_last = 1; *out_last = map_tick; if (out_rej) *out_rej = 7; return 0;
        }
        if (!cb_skip_empty(b + 0x148)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 1, 1, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    case CB_KIND_DRILL:
        if (b[0x219] != 0U) { if (out_rej) *out_rej = 3; return 0; }
        if (b[0x238] != 0U) {
            *out_recent_last = 1; *out_last = map_tick + (uint64_t)b[0x238]; if (out_rej) *out_rej = 7; return 0;
        }
        if (!cb_skip_empty(b + 0x148)) {
            if (out_rej) *out_rej = 4;
            return 0;
        }
        return cb_skip_load_goocb_nets(b, map_tick, 0, has_wire, out_rnet, out_gnet,
                                       out_recent_last, out_last, out_rej);
    default:
        return 0;
    }
}

static int cb_skip_ensure_slab(size_t count, int need_skip_flags) {
    uint32_t ht_cap = 256U;
    while (ht_cap < count * 2U + 16U) {
        if (ht_cap >= (1U << 24)) return 0;
        ht_cap <<= 1;
    }
    size_t sz = 0;
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // always_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // always_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(CbSkipDual);       // dual_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(const uint8_t *);  // net_ptrs
    sz = cb_skip_align_up(sz, 64) + (count + 1U) * sizeof(uint32_t);  // net_off
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);          // net_has_comb
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // csr_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // csr_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // csr_comb_id
    sz = cb_skip_align_up(sz, 64) + count * sizeof(CbSkipCombMeta);   // comb_meta
    sz = cb_skip_align_up(sz, 64) + count * sizeof(CbSkipCombEs);     // comb_es
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // comb_woken_gen
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // comb_settle_a
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // comb_settle_b
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // woken_items
    sz = cb_skip_align_up(sz, 64) + count * sizeof(uint32_t);         // woken_orig_idx
    sz = cb_skip_align_up(sz, 64) + count * sizeof(void *);           // run_items
    sz = cb_skip_align_up(sz, 64) + (size_t)ht_cap * sizeof(CbSkipHashSlot);
    if (need_skip_flags) {
        sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);      // skip_flags
        sz = cb_skip_align_up(sz, 64) + count * sizeof(uint8_t);      // skip_kind
    }
    sz = cb_skip_align_up(sz, 4096);

    if (cfg_cb_prep) {
        sz = cb_skip_align_up(sz, 64) + ((count + 63U) / 64U) * sizeof(uint64_t); // always_bits
        sz = cb_skip_align_up(sz, 64) + ((count + 63U) / 64U) * sizeof(uint64_t); // woken_bits
    }
    if (sz > cb_skip.slab_cap || (need_skip_flags && !cb_skip.skip_flags)) {
        if (cb_skip.slab && cb_skip.slab_cap) {
            VirtualFree(cb_skip.slab, 0, MEM_RELEASE);
            cb_skip.slab = NULL;
            cb_skip.slab_cap = 0;
        }
        size_t alloc_sz = cb_skip_align_up(sz + (sz >> 2), 4096);
        uint8_t *p = (uint8_t *)VirtualAlloc(NULL, alloc_sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) return 0;
        cb_skip.slab = p;
        cb_skip.slab_cap = alloc_sz;
    }

    size_t off = 0;
    uint8_t *base = cb_skip.slab;
    off = cb_skip_align_up(off, 64); cb_skip.always_items    = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.always_orig_idx = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.dual_items      = (CbSkipDual *)(base + off);     off += count * sizeof(CbSkipDual);
    off = cb_skip_align_up(off, 64); cb_skip.net_ptrs        = (const uint8_t **)(base + off); off += count * sizeof(const uint8_t *);
    off = cb_skip_align_up(off, 64); cb_skip.net_off         = (uint32_t *)(base + off);       off += (count + 1U) * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.net_has_comb    = (uint8_t *)(base + off);        off += count * sizeof(uint8_t);
    off = cb_skip_align_up(off, 64); cb_skip.csr_items       = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.csr_orig_idx    = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.csr_comb_id     = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.comb_meta       = (CbSkipCombMeta *)(base + off); off += count * sizeof(CbSkipCombMeta);
    off = cb_skip_align_up(off, 64); cb_skip.comb_es         = (CbSkipCombEs *)(base + off);   off += count * sizeof(CbSkipCombEs);
    off = cb_skip_align_up(off, 64); cb_skip.comb_woken_gen  = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.comb_settle_a   = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.comb_settle_b   = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.woken_items     = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.woken_orig_idx  = (uint32_t *)(base + off);       off += count * sizeof(uint32_t);
    off = cb_skip_align_up(off, 64); cb_skip.run_items       = (void **)(base + off);          off += count * sizeof(void *);
    off = cb_skip_align_up(off, 64); cb_skip.ht              = (CbSkipHashSlot *)(base + off); off += (size_t)ht_cap * sizeof(CbSkipHashSlot);
    if (need_skip_flags) {
        off = cb_skip_align_up(off, 64); cb_skip.skip_flags  = (uint8_t *)(base + off);        off += count * sizeof(uint8_t);
        off = cb_skip_align_up(off, 64); cb_skip.skip_kind   = (uint8_t *)(base + off); off += count;
    } else {
        cb_skip.skip_flags = NULL;
        cb_skip.skip_kind  = NULL;
    }
    cb_skip.always_bits = NULL;
    cb_skip.woken_bits  = NULL;
    if (cfg_cb_prep) {
        size_t bytes = ((count + 63U) / 64U) * sizeof(uint64_t);
        off = cb_skip_align_up(off, 64); cb_skip.always_bits = (uint64_t *)(base + off);       off += bytes;
        off = cb_skip_align_up(off, 64); cb_skip.woken_bits  = (uint64_t *)(base + off);
        memset(cb_skip.always_bits, 0, bytes);
        memset(cb_skip.woken_bits, 0, bytes);
    }
    cb_skip.ht_cap = ht_cap;
    return 1;
}

FA_INLINE CbSkipHashSlot *cb_skip_ht_get_or_insert(const uint8_t *net, uint32_t *io_nnets) {
    uint32_t mask = cb_skip.ht_cap - 1U;
    uint32_t idx = cb_skip_hash_ptr(net) & mask;
    for (;;) {
        CbSkipHashSlot *s = &cb_skip.ht[idx];
        if (!s->net) {
            uint32_t nid = (*io_nnets)++;
            s->net = net;
            s->nid = nid;
            s->count = 0U;
            cb_skip.net_ptrs[nid] = net;
            return s;
        }
        if (s->net == net) return s;
        idx = (idx + 1U) & mask;
    }
}

FA_INLINE CbSkipHashSlot *cb_skip_ht_find(const uint8_t *net) {
    uint32_t mask = cb_skip.ht_cap - 1U;
    uint32_t idx = cb_skip_hash_ptr(net) & mask;
    for (;;) {
        CbSkipHashSlot *s = &cb_skip.ht[idx];
        if (s->net == net) return s;
        if (!s->net) return NULL;
        idx = (idx + 1U) & mask;
    }
}

static int cb_skip_rebuild(void *cbm, void **begin, size_t count, uint64_t map_tick, int mode) {
    int need_flags = (mode == 2);
    if (!cb_skip_ensure_slab(count, need_flags)) {
        cb_skip.built = 0;
        return 0;
    }

    memset(cb_skip.ht, 0, (size_t)cb_skip.ht_cap * sizeof(CbSkipHashSlot));
    if (need_flags) {
        memset(cb_skip.skip_flags, 0, count * sizeof(uint8_t));
        memset(cb_skip.skip_kind, 0, count * sizeof(uint8_t));
    }

    uint32_t n_always = 0U, n_dual = 0U, n_nets = 0U, n_csr = 0U, n_nowire = 0U, n_comb = 0U;
    uint32_t settle_count = 0U;
    uint64_t settle_max_tick = 0ULL;

    memset(cb_skip.stat_rej, 0, sizeof(cb_skip.stat_rej));
    memset(cb_skip.stat_elig_by_kind, 0, sizeof(cb_skip.stat_elig_by_kind));
    cb_skip.stat_ins_flg_logi  = 0ULL;
    cb_skip.stat_ins_flg_hand  = 0ULL;
    cb_skip.stat_ins_flg_other = 0ULL;

    // Pass 1: classify, collect always/dual/comb, count per-network CSR buckets.
    // During rebuild, woken_orig_idx[i] temporarily stores cid_plus1 for pass 2.
    for (size_t i = 0; i < count; i++) {
        void *item = begin[i];
        int kind = -1, recent = 0, rej = 0;
        const uint8_t *rnet = NULL, *gnet = NULL;
        double *eptr = NULL;
        double usage = 0.0;
        uint64_t last = 0ULL;
        int elig = cb_skip_classify_item(item, map_tick, &kind, &rnet, &gnet,
                                         &eptr, &usage, &recent, &last, &rej);
        if (!elig) {
            if (rej >= 0 && rej < 12) cb_skip.stat_rej[rej]++;
            cb_skip.always_items[n_always] = item;
            cb_skip.always_orig_idx[n_always] = (uint32_t)i;
            if (cb_skip.always_bits) cb_skip.always_bits[i >> 6] |= 1ULL << (i & 63U);
            n_always++;
            if (recent) {
                settle_count++;
                if (last > settle_max_tick) settle_max_tick = last;
            }
            cb_skip.woken_orig_idx[i] = 0U;
            continue;
        }
        if (kind >= 0 && kind < CB_KIND_COUNT) cb_skip.stat_elig_by_kind[kind]++;
        uint32_t cid_plus1 = 0U;
        if (kind == CB_KIND_DEC || kind == CB_KIND_ARI) {
            uint32_t cid = n_comb++;
            cb_skip.comb_meta[cid].item     = item;
            cb_skip.comb_meta[cid].orig_idx = (uint32_t)i;
            cb_skip.comb_meta[cid].pad      = 0U;
            cb_skip.comb_es[cid].eptr       = eptr;
            cb_skip.comb_es[cid].usage      = usage;
            cid_plus1 = cid + 1U;
        }
        cb_skip.woken_orig_idx[i] = cid_plus1;

        if (need_flags) {
            cb_skip.skip_flags[i] = 1U;
            cb_skip.skip_kind[i]  = (uint8_t)kind;
        }
        if (!rnet && !gnet) {
            n_nowire++;
        } else if (rnet && gnet) {
            CbSkipDual *d = &cb_skip.dual_items[n_dual++];
            d->item     = item;
            d->rnet     = rnet;
            d->gnet     = gnet;
            d->orig_idx = (uint32_t)i;
            d->comb_id  = cid_plus1;
        } else {
            const uint8_t *net = rnet ? rnet : gnet;
            CbSkipHashSlot *s = cb_skip_ht_get_or_insert(net, &n_nets);
            s->count++;
            n_csr++;
        }
    }

    // Build CSR offsets
    uint32_t cur = 0U;
    for (uint32_t k = 0; k < n_nets; k++) {
        cb_skip.net_off[k] = cur;
        cb_skip.net_has_comb[k] = 0U;
        CbSkipHashSlot *s = cb_skip_ht_find(cb_skip.net_ptrs[k]);
        if (s) {
            cur += s->count;
            s->count = cb_skip.net_off[k]; // write cursor for pass 2
        }
    }
    cb_skip.net_off[n_nets] = cur;

    // Pass 2: scatter single-wire eligible items into CSR buckets
    if (n_csr > 0U) {
        for (size_t i = 0; i < count; i++) {
            if (need_flags && cb_skip.skip_flags[i] == 0U) continue;
            void *item = begin[i];
            int kind = -1, recent = 0;
            const uint8_t *rnet = NULL, *gnet = NULL;
            uint64_t last = 0ULL;
            if (!cb_skip_classify_item(item, map_tick, &kind, &rnet, &gnet,
                                       NULL, NULL, &recent, &last, NULL)) {
                continue;
            }
            if ((rnet != NULL) == (gnet != NULL)) continue; // skip nowire and dual
            const uint8_t *net = rnet ? rnet : gnet;
            CbSkipHashSlot *s = cb_skip_ht_find(net);
            if (!s) continue;
            uint32_t cid_plus1 = cb_skip.woken_orig_idx[i];
            uint32_t dst = s->count++;
            cb_skip.csr_items[dst]    = item;
            cb_skip.csr_orig_idx[dst] = (uint32_t)i;
            cb_skip.csr_comb_id[dst]  = cid_plus1;
            if (cid_plus1 != 0U) cb_skip.net_has_comb[s->nid] = 1U;
        }
    }

    if (n_comb > 0U) {
        memset(cb_skip.comb_woken_gen, 0, n_comb * sizeof(uint32_t));
    }
    cb_skip.comb_gen        = 1U;
    cb_skip.n_comb_settle   = 0U;
    cb_skip.comb_settle_buf = 0U;

    cb_skip.cached_cbm      = cbm;
    cb_skip.cached_begin    = begin;
    cb_skip.cached_end      = begin + count;
    cb_skip.cached_count    = count;
    cb_skip.settle_count    = settle_count;
    cb_skip.settle_max_tick = settle_max_tick;
    cb_skip.n_always        = n_always;
    cb_skip.n_dual          = n_dual;
    cb_skip.n_nets          = n_nets;
    cb_skip.n_csr           = n_csr;
    cb_skip.n_nowire        = n_nowire;
    cb_skip.n_comb          = n_comb;
    cb_skip.built           = 1;
    cb_skip.stat_rebuilds++;
    return 1;
}

static void cb_skip_sort_u32(uint32_t *a, uint32_t n) {
    if (n <= 1U) return;
    struct { uint32_t lo, hi; } stk[64];
    int top = 0;
    stk[top].lo = 0U;
    stk[top].hi = n - 1U;
    top++;
    while (top > 0) {
        top--;
        uint32_t lo = stk[top].lo;
        uint32_t hi = stk[top].hi;
        if (hi - lo <= 24U) {
            for (uint32_t i = lo + 1U; i <= hi; i++) {
                uint32_t v = a[i];
                uint32_t j = i;
                while (j > lo && a[j - 1U] > v) {
                    a[j] = a[j - 1U];
                    j--;
                }
                a[j] = v;
            }
            continue;
        }
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t pivot = a[mid];
        uint32_t i = lo, j = hi;
        for (;;) {
            while (a[i] < pivot) i++;
            while (a[j] > pivot) j--;
            if (i >= j) break;
            uint32_t tmp = a[i];
            a[i] = a[j];
            a[j] = tmp;
            i++;
            j--;
        }
        if (j - lo < hi - (j + 1U)) {
            if (j + 1U < hi) { stk[top].lo = j + 1U; stk[top].hi = hi; top++; }
            if (lo < j)      { stk[top].lo = lo;     stk[top].hi = j;  top++; }
        } else {
            if (lo < j)      { stk[top].lo = lo;     stk[top].hi = j;  top++; }
            if (j + 1U < hi) { stk[top].lo = j + 1U; stk[top].hi = hi; top++; }
        }
    }
}

FA_INLINE void cb_skip_drain_combinators(void) {
    const uint32_t n = cb_skip.n_comb;
    if (n == 0U) return;
    const uint32_t gen = cb_skip.comb_gen;
    const uint32_t *wgen = cb_skip.comb_woken_gen;
    const CbSkipCombEs *es = cb_skip.comb_es;
    for (;;) {
        size_t s = (size_t)fa_atomic_fetch_add_u64(&cb_skip.comb_drain_idx, 256U);
        if (s >= n) return;
        size_t e = s + 256U;
        if (e > n) e = n;
        for (size_t k = s; k < e; k++) {
            if (k + 16U < e && es[k + 16U].eptr) {
                fa_prefetch_write(es[k + 16U].eptr);
            }
            if (wgen[k] != gen && es[k].eptr) {
                double *ep = es[k].eptr;
                double val = *ep - es[k].usage;
                if (val >= 0.0) *ep = val;
            }
        }
    }
}

// Writes the always and woken items to out in the order of the game's list,
// as the sort and merge below does. Clears woken_bits again. An index which
// occurs twice leaves the result shorter than n_always + n_woken.
static uint32_t cb_skip_merge_bits(void **begin, size_t count, uint32_t n_woken, void **out) {
    const uint32_t *w = cb_skip.woken_orig_idx;
    uint64_t *wb = cb_skip.woken_bits;
    const uint64_t *ab = cb_skip.always_bits;
    void **always = cb_skip.always_items;
    for (uint32_t i = 0; i < n_woken; i++) wb[w[i] >> 6] |= 1ULL << (w[i] & 63U);
    uint32_t n = 0U, ia = 0U;
    size_t words = (count + 63U) / 64U;
    for (size_t k = 0; k < words; k++) {
        uint64_t a = ab[k], m = a | wb[k];
        wb[k] = 0ULL;
        while (m) {
            unsigned b = (unsigned)fa_ctz64(m);
            m &= m - 1U;
            uint32_t is_always = (uint32_t)(a >> b) & 1U;
            void **src = is_always ? &always[ia] : &begin[k * 64U + b];
            ia += is_always;
            out[n++] = *src;
        }
    }
    return n;
}

static void fa_cbm_prepare_core(void *cbm_ptr, uint64_t map_tick, int mode) {
    uint8_t *cbm = (uint8_t *)cbm_ptr;
    void **begin = *(void ***)(cbm + fa_cbm.begin_off);
    void **end   = *(void ***)(cbm + fa_cbm.end_off);
    if (end < begin) {
        cb_skip.active_tick = 0;
        return;
    }
    size_t count = (size_t)(end - begin);

    int32_t was_dirty = fa_atomic_xchg_i32(&cb_skip.dirty, 0);
    int hard_inval = !cb_skip.built ||
                     was_dirty != 0 ||
                     cbm_ptr != cb_skip.cached_cbm ||
                     begin != cb_skip.cached_begin ||
                     end != cb_skip.cached_end ||
                     map_tick != cb_skip.last_tick + 1ULL;
    if (hard_inval) cb_skip.settle_retries = 0U;
    int settle_inval = !hard_inval &&
                       cb_skip.settle_count > 0U &&
                       cb_skip.settle_retries < 2U &&
                       map_tick > cb_skip.settle_max_tick + 1ULL;
    if (settle_inval) cb_skip.settle_retries++;
    int need_rebuild = hard_inval || settle_inval;
    cb_skip.last_tick = map_tick;

    if (count < CB_SKIP_MIN_COUNT || mode <= 0 || mode > 3) {
        cb_skip.active_tick = 0;
        return;
    }
    if (need_rebuild) {
        if (!cb_skip_rebuild(cbm_ptr, begin, count, map_tick, mode)) {
            cb_skip.active_tick = 0;
            return;
        }
    }

    // Undo previous tick's mode-2 skip_flags unmarks (if not freshly rebuilt)
    if (mode == 2 && !need_rebuild && cb_skip.skip_flags && cb_skip.n_woken > 0U) {
        for (uint32_t i = 0; i < cb_skip.n_woken; i++) {
            cb_skip.skip_flags[cb_skip.woken_orig_idx[i]] = 1U;
        }
    }

    fa_atomic_store_u64(&cb_skip.comb_drain_idx, 0U);
    uint32_t gen = ++cb_skip.comb_gen;
    if (gen == 0U) {
        if (cb_skip.n_comb > 0U) memset(cb_skip.comb_woken_gen, 0, cb_skip.n_comb * sizeof(uint32_t));
        gen = cb_skip.comb_gen = 1U;
    }
    uint32_t *settle_prev = cb_skip.comb_settle_buf ? cb_skip.comb_settle_b : cb_skip.comb_settle_a;
    uint32_t *settle_next = cb_skip.comb_settle_buf ? cb_skip.comb_settle_a : cb_skip.comb_settle_b;
    uint32_t n_settle_next = 0U;
    uint32_t woken_comb = 0U;

    uint32_t n_woken = 0U;
    // Step A: Re-wake combinators still settling from the previous tick
    for (uint32_t i = 0; i < cb_skip.n_comb_settle; i++) {
        uint32_t cid = settle_prev[i];
        const uint8_t *b = (const uint8_t *)cb_skip.comb_meta[cid].item - 0x18;
        if (b[0x2b8] != 0U || b[0x2d8] != 0U ||
            (map_tick >= 2ULL && fa_read_u64(b + 0x168) >= map_tick - 1ULL)) {
            cb_skip.comb_woken_gen[cid] = gen;
            if (mode == 1) cb_skip.woken_items[n_woken] = cb_skip.comb_meta[cid].item;
            else cb_skip.woken_orig_idx[n_woken] = cb_skip.comb_meta[cid].orig_idx;
            n_woken++;
            woken_comb++;
            settle_next[n_settle_next++] = cid;
            cb_skip.stat_comb_settle_wakes++;
        }
    }

    // Step B: Scan unique CircuitNetwork* changed flags
    uint32_t active_nets = 0U;
    const uint32_t n_nets = cb_skip.n_nets;
    for (uint32_t k = 0; k < n_nets; k++) {
        if (k + 8U < n_nets) {
            fa_prefetch_t0(cb_skip.net_ptrs[k + 8U]);
        }
        if (cb_skip.net_ptrs[k][0x28] != 0U) {
            active_nets++;
            uint32_t s = cb_skip.net_off[k];
            uint32_t e = cb_skip.net_off[k + 1U];
            uint32_t n = e - s;
            if (!cb_skip.net_has_comb[k]) {
                if (mode == 1) {
                    memcpy(cb_skip.woken_items + n_woken, cb_skip.csr_items + s, n * sizeof(void *));
                } else {
                    memcpy(cb_skip.woken_orig_idx + n_woken, cb_skip.csr_orig_idx + s, n * sizeof(uint32_t));
                }
                n_woken += n;
            } else {
                for (uint32_t j = s; j < e; j++) {
                    uint32_t cid_p1 = cb_skip.csr_comb_id[j];
                    if (cid_p1 != 0U) {
                        uint32_t cid = cid_p1 - 1U;
                        if (cb_skip.comb_woken_gen[cid] == gen) continue;
                        cb_skip.comb_woken_gen[cid] = gen;
                        settle_next[n_settle_next++] = cid;
                        woken_comb++;
                    }
                    if (mode == 1) cb_skip.woken_items[n_woken] = cb_skip.csr_items[j];
                    else cb_skip.woken_orig_idx[n_woken] = cb_skip.csr_orig_idx[j];
                    n_woken++;
                }
            }
        }
    }

    // Step C: Dual-wire items
    const uint32_t n_dual = cb_skip.n_dual;
    for (uint32_t i = 0; i < n_dual; i++) {
        const CbSkipDual *d = &cb_skip.dual_items[i];
        if ((d->rnet[0x28] | d->gnet[0x28]) != 0U) {
            if (d->comb_id != 0U) {
                uint32_t cid = d->comb_id - 1U;
                if (cb_skip.comb_woken_gen[cid] == gen) continue;
                cb_skip.comb_woken_gen[cid] = gen;
                settle_next[n_settle_next++] = cid;
                woken_comb++;
            }
            if (mode == 1) cb_skip.woken_items[n_woken] = d->item;
            else cb_skip.woken_orig_idx[n_woken] = d->orig_idx;
            n_woken++;
        }
    }

    cb_skip.comb_settle_buf ^= 1U;
    cb_skip.n_comb_settle = n_settle_next;
    cb_skip.n_woken = n_woken;
    cb_skip.stat_ticks++;
    cb_skip.stat_total_items   += count;
    cb_skip.stat_always_items  += cb_skip.n_always;
    cb_skip.stat_woken_items   += n_woken;
    cb_skip.stat_skipped_items += (count - (size_t)cb_skip.n_always - (size_t)n_woken);
    cb_skip.stat_active_nets   += active_nets;
    cb_skip.stat_total_nets    += n_nets;
    cb_skip.stat_nowire_items  += cb_skip.n_nowire;
    if (cb_skip.n_comb >= woken_comb) {
        cb_skip.stat_comb_drained += (cb_skip.n_comb - woken_comb);
    }

    if (mode == 1) {
        cb_skip.active_tick = 1;
    } else if (mode == 2) {
        for (uint32_t i = 0; i < n_woken; i++) {
            cb_skip.skip_flags[cb_skip.woken_orig_idx[i]] = 2U;
        }
        cb_skip.active_tick = 2;
    } else {
        if (n_woken == 0U) {
            cb_skip.run_ptr = cb_skip.always_items;
            cb_skip.n_run   = cb_skip.n_always;
        } else {
            uint32_t ia = 0U, iw = 0U, out = 0U;
            const uint32_t na = cb_skip.n_always;
            uint32_t bits_n = 0U;
            if (cb_skip.woken_bits) {
                // Shadow mode keeps the list of the bitmap in woken_items,
                // which mode 3 does not use otherwise.
                void **dst = cfg_cb_prep == 2 ? cb_skip.woken_items : cb_skip.run_items;
                bits_n = cb_skip_merge_bits(begin, count, n_woken, dst);
                cb_skip.stat_prep_ticks++;
                if (bits_n != na + n_woken) cb_skip.stat_prep_fallback++;
                if (cfg_cb_prep == 1 && bits_n == na + n_woken) {
                    cb_skip.run_ptr = cb_skip.run_items;
                    cb_skip.n_run   = bits_n;
                    cb_skip.active_tick = 3;
                    return;
                }
            }
            cb_skip_sort_u32(cb_skip.woken_orig_idx, n_woken);
            while (ia < na && iw < n_woken) {
                if (cb_skip.always_orig_idx[ia] < cb_skip.woken_orig_idx[iw]) {
                    cb_skip.run_items[out++] = cb_skip.always_items[ia++];
                } else {
                    cb_skip.run_items[out++] = begin[cb_skip.woken_orig_idx[iw++]];
                }
            }
            while (ia < na) cb_skip.run_items[out++] = cb_skip.always_items[ia++];
            while (iw < n_woken) cb_skip.run_items[out++] = begin[cb_skip.woken_orig_idx[iw++]];
            if (cfg_cb_prep == 2 && cb_skip.woken_bits &&
                (bits_n != out || memcmp(cb_skip.woken_items, cb_skip.run_items, out * sizeof(void *)) != 0)) {
                cb_skip.stat_prep_mismatch++;
            }
            cb_skip.run_ptr = cb_skip.run_items;
            cb_skip.n_run   = out;
        }
        cb_skip.active_tick = 3;
    }
}

static FA_WORKER_FN void WINAPI fa_cbm_prepare_wrap(void *cbm_ptr, uint64_t map_tick, uint32_t workers) {
    orig_cbm_prepare(cbm_ptr, map_tick, workers);
    if (FA_LIKELY(cb_skip_active)) {
        fa_cbm_prepare_core(cbm_ptr, map_tick, cfg_cb_skip);
    }
}

static void fa_cb_skip_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    if (cfg_cb_skip <= 0) return;
    uint64_t sc = 0, smm = 0;
    uint32_t mm_kind = 0, mm_off = 0, mm_mt = 0;
    for (int i = 0; i < 64; i++) {
        sc  += cb_skip_wstats[i].shadow_checked;
        smm += cb_skip_wstats[i].shadow_mismatch;
        if (cb_skip_wstats[i].shadow_mismatch && !mm_off && !mm_mt && !mm_kind) {
            mm_kind = cb_skip_wstats[i].first_mm_kind;
            mm_off  = cb_skip_wstats[i].first_mm_off;
            mm_mt   = cb_skip_wstats[i].first_mm_mt;
        }
    }
    uint32_t cls_ok = 0;
    for (int k = 0; k < CB_KIND_COUNT; k++) {
        if (fa_cb_skip.classes[k].valid) cls_ok++;
    }
    double ticks = cb_skip.stat_ticks ? (double)cb_skip.stat_ticks : 1.0;
    double tot_pct = cb_skip.stat_total_items ? 100.0 / (double)cb_skip.stat_total_items : 0.0;
    int off = snprintf(buf, cap,
        "[FA CB SKIP] on=%d err=%d ticks=%llu rebuilds=%llu cls=%u/%u es=%u inv=%u/%u(fail=%u) nets/t=%.1f act_nets/t=%.2f | "
        "always/t=%.1f woken/t=%.1f nowire/t=%.1f skip=%.1f%% | shadow=%llu mm=%llu(k=%u,off=0x%x,mt=%u) | "
        "rej=[vt=%llu,inact=%llu,flg=%llu,out=%llu,nc=%llu,st=%llu,last=%llu] ins_hand=%llu\n",
        cb_skip_active, fa_cb_skip.fail_step,
        (unsigned long long)cb_skip.stat_ticks,
        (unsigned long long)cb_skip.stat_rebuilds,
        cls_ok, (unsigned)CB_KIND_COUNT, (unsigned)fa_cb_skip.es_valid,
        fa_cb_skip.inval_installed, fa_cb_skip.inval_count, fa_cb_skip.inval_failed,
        (double)cb_skip.stat_total_nets / ticks,
        (double)cb_skip.stat_active_nets / ticks,
        (double)cb_skip.stat_always_items / ticks,
        (double)cb_skip.stat_woken_items / ticks,
        (double)cb_skip.stat_nowire_items / ticks,
        (double)cb_skip.stat_skipped_items * tot_pct,
        (unsigned long long)sc, (unsigned long long)smm, mm_kind, mm_off, mm_mt,
        (unsigned long long)cb_skip.stat_rej[1], (unsigned long long)cb_skip.stat_rej[2],
        (unsigned long long)cb_skip.stat_rej[3], (unsigned long long)cb_skip.stat_rej[4],
        (unsigned long long)cb_skip.stat_rej[5], (unsigned long long)cb_skip.stat_rej[6],
        (unsigned long long)cb_skip.stat_rej[7],
        (unsigned long long)cb_skip.stat_ins_flg_hand);
    if (cfg_cb_prep && off > 0 && (size_t)off < cap) {
        int n = snprintf(buf + off, cap - (size_t)off, "[FA CB PREP] mode=%d ticks=%lu fallback=%lu mismatch=%lu\n",
            cfg_cb_prep, (unsigned long)cb_skip.stat_prep_ticks,
            (unsigned long)cb_skip.stat_prep_fallback, (unsigned long)cb_skip.stat_prep_mismatch);
        if (n > 0) off += n;
    }
    if (off > 0 && (size_t)off < cap) {
        int n = snprintf(buf + off, cap - (size_t)off,
            "[FA CB SKIP ELIG] ins=%llu dec=%llu ari=%llu asm=%llu agt=%llu belt=%llu fur=%llu ac=%llu lamp=%llu drill=%llu disp=%llu logi=%llu | comb_drain/t=%.1f comb_settle/t=%.2f\n",
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_INS],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_DEC],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_ARI],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_ASM],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_AGT],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_BELT],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_FUR],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_AC],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_LAMP],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_DRILL],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_DISP],
            (unsigned long long)cb_skip.stat_elig_by_kind[CB_KIND_LOGI],
            (double)cb_skip.stat_comb_drained / ticks,
            (double)cb_skip.stat_comb_settle_wakes / ticks);
        if (n > 0) off += n;
    }
    if (cfg_cb_skip == 2 && off > 0 && (size_t)off < cap) {
        uint64_t always_cyc = 0, woken_cyc = 0, skipped_cyc = 0;
        CbSkipDiagCls merged[FA_CB_SKIP_MAX_DIAG];
        uint32_t mcnt = 0;
        for (int i = 0; i < 64; i++) {
            always_cyc  += cb_skip_wstats[i].total_always_cyc;
            woken_cyc   += cb_skip_wstats[i].total_woken_cyc;
            skipped_cyc += cb_skip_wstats[i].total_skipped_cyc;
            for (uint32_t j = 0; j < cb_skip_wstats[i].cls_count; j++) {
                const CbSkipDiagCls *c = &cb_skip_wstats[i].cls[j];
                uint32_t k = 0;
                for (; k < mcnt; k++) {
                    if (merged[k].fn_addr == c->fn_addr) {
                        merged[k].count += c->count;
                        merged[k].cyc   += c->cyc;
                        break;
                    }
                }
                if (k == mcnt && mcnt < FA_CB_SKIP_MAX_DIAG) {
                    merged[mcnt++] = *c;
                }
            }
        }
        uint64_t tot_cyc = always_cyc + woken_cyc + skipped_cyc;
        double inv_tot_cyc = tot_cyc ? 100.0 / (double)tot_cyc : 0.0;
        double inv_alw_cyc = always_cyc ? 100.0 / (double)always_cyc : 0.0;
        int n = snprintf(buf + off, cap - (size_t)off,
            "[FA CB SKIP CYC] always=%.1f%% woken=%.1f%% skipped=%.1f%%\n",
            (double)always_cyc * inv_tot_cyc,
            (double)woken_cyc * inv_tot_cyc,
            (double)skipped_cyc * inv_tot_cyc);
        if (n > 0) off += n;
        for (uint32_t i = 1; i < mcnt; i++) {
            CbSkipDiagCls key = merged[i];
            uint32_t j = i;
            while (j > 0 && merged[j - 1].cyc < key.cyc) {
                merged[j] = merged[j - 1];
                j--;
            }
            merged[j] = key;
        }
        uint32_t show = mcnt < 12U ? mcnt : 12U;
        if (show > 0 && (size_t)off < cap) {
            n = snprintf(buf + off, cap - (size_t)off, "[FA CB SKIP ALWAYS]");
            if (n > 0) off += n;
            for (uint32_t i = 0; i < show && (size_t)off < cap; i++) {
                double c_per_t = (double)merged[i].count / ticks;
                double pct_alw = (double)merged[i].cyc * inv_alw_cyc;
                double cyc_it  = merged[i].count ? (double)merged[i].cyc / (double)merged[i].count : 0.0;
                n = snprintf(buf + off, cap - (size_t)off, " 0x%llx:%.1f/t(%.1f%%,%.0fc)",
                             (unsigned long long)(merged[i].fn_addr - exe_base),
                             c_per_t, pct_alw, cyc_it);
                if (n > 0) off += n;
            }
            if ((size_t)off + 1U < cap) {
                buf[off++] = '\n';
                buf[off] = '\0';
            }
        }
    }
}

static size_t cb_skip_emit_inval_stub(uintptr_t addr, size_t func_len,
                                      uint8_t *slot, size_t slot_cap,
                                      uint64_t dirty_addr, uint64_t extra_addr,
                                      size_t need_bytes) {
    if (!addr || func_len < need_bytes || !slot || slot_cap < 48U) return 0;
    const uint8_t *src = (const uint8_t *)addr;
    size_t pos = 0;
    uint8_t reloc[32];
    uint32_t ins_offs[16];
    uint32_t ins_lens[16];
    uint8_t  ins_rip[16];
    int32_t  ins_disp[16];
    uint32_t nins = 0;

    while (pos < need_bytes) {
        if (nins >= 16U || pos >= sizeof(reloc)) return 0;
        X86Insn ins;
        if (!x86_decode_insn(src + pos, func_len - pos, &ins) || !ins.len ||
            ins.is_branch || ins.pfx_other || ins.has_lock) {
            return 0;
        }
        if (pos + ins.len > sizeof(reloc)) return 0;
        memcpy(reloc + pos, src + pos, ins.len);
        ins_offs[nins] = (uint32_t)pos;
        ins_lens[nins] = (uint32_t)ins.len;
        ins_rip[nins]  = (uint8_t)(ins.is_rip_rel ? 1U : 0U);
        ins_disp[nins] = ins.disp;
        nins++;
        pos += ins.len;
    }

    // Header:
    //   mov r11, dirty_addr         (49 bb <8>)        = 10 bytes
    //   mov dword ptr [r11], 1      (41 c7 03 01 00 00 00) = 7 bytes
    //   [optional extra_addr store]                    = 17 bytes
    //   [relocated stolen bytes]                        = pos bytes
    //   jmp qword ptr [rip+0] <ret> (ff 25 00 00 00 00 <8>) = 14 bytes
    size_t total = 17U + (extra_addr ? 17U : 0U) + pos + 14U;
    if (total > slot_cap) return 0;

    size_t o = 0;
    slot[o++] = 0x49; slot[o++] = 0xbb;
    memcpy(slot + o, &dirty_addr, 8); o += 8;
    slot[o++] = 0x41; slot[o++] = 0xc7; slot[o++] = 0x03;
    slot[o++] = 0x01; slot[o++] = 0x00; slot[o++] = 0x00; slot[o++] = 0x00;
    if (extra_addr) {
        slot[o++] = 0x49; slot[o++] = 0xbb;
        memcpy(slot + o, &extra_addr, 8); o += 8;
        slot[o++] = 0x41; slot[o++] = 0xc7; slot[o++] = 0x03;
        slot[o++] = 0x01; slot[o++] = 0x00; slot[o++] = 0x00; slot[o++] = 0x00;
    }

    size_t code_base = o;
    memcpy(slot + code_base, reloc, pos);
    for (uint32_t k = 0; k < nins; k++) {
        if (!ins_rip[k]) continue;
        uint32_t ilen = ins_lens[k];
        if (ilen < 4U) return 0;
        uintptr_t target = addr + ins_offs[k] + ilen + (uintptr_t)(intptr_t)ins_disp[k];
        if (target >= addr && target < addr + pos) return 0;
        intptr_t rel = (intptr_t)target - (intptr_t)(slot + code_base + ins_offs[k] + ilen);
        if (rel < INT32_MIN || rel > INT32_MAX) return 0;
        int32_t nd = (int32_t)rel;
        memcpy(slot + code_base + ins_offs[k] + ilen - 4U, &nd, 4);
    }
    o += pos;

    FaPatch back = fa_jump_patch((uintptr_t)(slot + o), addr + pos);
    memcpy(slot + o, back.bytes, back.size);
    return pos;
}

static uint32_t cb_skip_inval_rva_2128(uint32_t sa_rva) {
    if (fa_2128 != FA_2128_STEAM) return sa_rva;
    if (sa_rva >= 0x0260000U && sa_rva < 0x0277000U) return sa_rva - 0x55e0U;
    if (sa_rva >= 0x0277000U && sa_rva < 0x02b0000U) return sa_rva - 0x5580U;
    if (sa_rva >= 0x0f80000U && sa_rva < 0x0fa0000U) return sa_rva - 0x6190U;
    if (sa_rva >= 0x1180000U && sa_rva < 0x1190000U) return sa_rva - 0x22c0U;
    return 0U;
}

static void install_cb_skip_detours(void) {
    if (!fa_2128 || cfg_cb_skip <= 0 || !cb_detour_active || cb_skip_active) return;

    cb_skip_init_classes_2128();
    uintptr_t cbm_slot_rva = (fa_2128 == FA_2128_STEAM) ? 0x2274798U : 0x22722e8U;
    uintptr_t cbm_prep_rva = (fa_2128 == FA_2128_STEAM) ? 0x265a90U  : 0x26b070U;
    if (!fa_cbm.slot || fa_cbm.vt_idx != 1U ||
        fa_cbm.slot != (uintptr_t *)(exe_base + cbm_slot_rva) ||
        fa_cbm.slot[-1] != exe_base + cbm_prep_rva) {
        fa_cb_skip.fail_step = 1;
        return;
    }

    uint8_t *stub_page = fa_alloc_exec_page(exe_base + 0x280000U, FA_CB_SKIP_STUB_SZ);
    if (!stub_page) {
        fa_cb_skip.fail_step = 2;
        return;
    }

    size_t nspec = sizeof(fa_cb_skip_inval_specs) / sizeof(fa_cb_skip_inval_specs[0]);
    uint32_t max_slots = FA_CB_SKIP_STUB_SZ / FA_CB_SKIP_SLOT_SZ;

    FaPatch patches[256];
    uint8_t is_req[256];
    uint8_t is_cbm_load[256];
    uint32_t seen_rva[256];
    uint32_t n_seen = 0;
    uint32_t n_patch = 0;
    uint64_t dirty_addr = (uint64_t)(uintptr_t)&cb_skip.dirty;

    for (size_t i = 0; i < nspec && n_patch < max_slots; i++) {
        const FaCbSkipInvalSpec *sp = &fa_cb_skip_inval_specs[i];
        uint32_t rva = cb_skip_inval_rva_2128(sp->rva);
        if (!rva) {
            if (sp->required) {
                fa_cb_skip.fail_step = (int)(10 + i);
                VirtualFree(stub_page, 0, MEM_RELEASE);
                return;
            }
            fa_cb_skip.inval_failed++;
            continue;
        }
        int dup = 0;
        for (uint32_t j = 0; j < n_seen; j++) {
            if (seen_rva[j] == rva) { dup = 1; break; }
        }
        if (dup) continue;
        seen_rva[n_seen++] = rva;
        fa_cb_skip.inval_count++;

        uintptr_t addr = exe_base + rva;
        uint8_t *slot = stub_page + (size_t)n_patch * FA_CB_SKIP_SLOT_SZ;
        intptr_t rel5 = (intptr_t)(uintptr_t)slot - (intptr_t)(addr + 5U);
        int use_rel5 = (rel5 >= INT32_MIN && rel5 <= INT32_MAX);
        size_t need = use_rel5 ? 5U : 14U;

        uint64_t extra = (sp->rva == FA_CB_SKIP_CBM_LOAD_RVA)
            ? (uint64_t)(uintptr_t)&eol_sort_reset_pending
            : 0ULL;
        if (!cb_skip_emit_inval_stub(addr, sp->len, slot, FA_CB_SKIP_SLOT_SZ, dirty_addr, extra, need)) {
            if (sp->required) {
                fa_cb_skip.fail_step = (int)(10 + i);
                VirtualFree(stub_page, 0, MEM_RELEASE);
                return;
            }
            fa_cb_skip.inval_failed++;
            continue;
        }

        FaPatch p;
        memset(&p, 0, sizeof(p));
        p.addr = addr;
        p.data = 0;
        if (use_rel5) {
            int32_t d = (int32_t)rel5;
            p.bytes[0] = 0xe9;
            memcpy(p.bytes + 1, &d, 4);
            p.size = 5;
        } else {
            p = fa_jump_patch(addr, (uintptr_t)slot);
        }
        is_req[n_patch]      = sp->required;
        is_cbm_load[n_patch] = (extra != 0ULL) ? 1U : 0U;
        patches[n_patch]     = p;
        n_patch++;
    }

    if (!fa_seal_code(stub_page, FA_CB_SKIP_STUB_SZ)) {
        fa_cb_skip.fail_step = 3;
        VirtualFree(stub_page, 0, MEM_RELEASE);
        return;
    }

    uint32_t installed = 0;
    for (uint32_t i = 0; i < n_patch; i++) {
        if (!fa_apply_patches(&patches[i], 1)) {
            if (is_req[i]) {
                fa_cb_skip.fail_step = (int)(200 + i);
                return;
            }
            fa_cb_skip.inval_failed++;
            continue;
        }
        if (is_cbm_load[i]) cbm_load_reset_hooked = 1;
        installed++;
    }
    fa_cb_skip.inval_installed = installed;

    // Hook ControlBehaviorManager::prepare (vtable slot 0)
    patch_iat_entry((void **)(fa_cbm.slot - 1),
                    (void *)(uintptr_t)fa_cbm_prepare_wrap,
                    (void **)&orig_cbm_prepare);
    if (fa_cbm.slot[-1] == (uintptr_t)fa_cbm_prepare_wrap && orig_cbm_prepare) {
        fa_cb_skip.valid = 1;
        cb_skip_active   = 1;
    } else {
        fa_cb_skip.fail_step = 4;
    }
}
