// Steady beacons (Linux EN_LAZY=3). Only the manager owner touches this
// table. Edits may come from other threads, so the entry hooks publish a
// dirty bit instead of inspecting source vectors or taking a manager lock.
typedef struct {
    EnWinDesc d;
    uint64_t generation;
    uint16_t id;
    int pending;
    double sum;
} EnLazyEntry;

static EnLazyEntry en_lazy_table[2048];
static volatile int32_t en_lazy_dirty;
static uint64_t en_lazy_generation;
static uintptr_t en_lazy_vt;
static const uintptr_t *en_lazy_vec;
static uint64_t en_lazy_hits, en_lazy_promotions, en_lazy_checks, en_lazy_mismatches;

static int en_lazy_install(void) {
    static const FaMarkSite edits[] = {
        {0x347380, 0x3427a0, 5, 0}, // ElectricSourceGroup::~ElectricSourceGroup
        {0x34ad80, 0x3461a0, 5, 0}, // ElectricSubNetwork::addConnection
        {0x3481b0, 0x3435d0, 5, 0}, // ElectricSourceGroup::insertMember
        {0x344190, 0x33f5b0, 5, 0}, // ElectricNetworkManager::load
        {0x342ac0, 0x33dee0, 8, 0}, // ElectricNetwork::mergeTo
        {0x34afe0, 0x346400, 5, 0}, // ElectricSubNetwork::removeConnection
        {0x348300, 0x343720, 5, 0}, // ElectricSourceGroup::removeMember
        {0x347ef0, 0x343310, 5, 0}, // ElectricSourceGroup::removeNetwork
        {0xc88fb0, 0xc818c0, 5, 0}, // Map::save
        {0x3406a0, 0x33bac0, 7, 0}, // ElectricEnergySource::setAvailableEnergy
        {0x341200, 0x33c620, 5, 0}, // ElectricEnergySource::setBufferSize
    };
    ExeVtable vt[8];
    int n = exe_class_vtables(".?AVBeaconPrototype@@", vt, 8);
    for (int i = 0; i < n; ++i) {
        if (vt[i].offset == 0) en_lazy_vt = vt[i].vt;
    }
    if (!en_lazy_vt || fa_en.stats_id_off != 8) return 0;
    // PrototypeList<EntityPrototype>::indexToPrototype
    en_lazy_vec = (const uintptr_t *)(exe_base +
        (fa_2128 == FA_2128_STEAM ? 0x2a44498 : 0x2a4c3d8));
    return fa_mark_sites(edits, sizeof(edits) / sizeof(edits[0]), &en_lazy_dirty);
}

static int en_lazy_beacon(const EnWinDesc *d) {
    if ((size_t)(d->end - d->beg) < (size_t)cfg_en_lazy_min * 48 ||
        !(d->drain > 0.0 && d->limit >= d->drain)) return 0;
    uint16_t id = *(const uint16_t *)((uint8_t *)d->g + fa_en.stats_id_off);
    const uintptr_t *beg = (const uintptr_t *)en_lazy_vec[0];
    const uintptr_t *end = (const uintptr_t *)en_lazy_vec[1];
    return beg && end > beg && id < (size_t)(end - beg) && beg[id] &&
           *(const uintptr_t *)beg[id] == en_lazy_vt;
}

static void *en_lazy_unique_net(const void *g_ptr) {
    const uint8_t *g = (const uint8_t *)g_ptr;
    const uint8_t *const *sbeg = *(const uint8_t *const *const *)(g + fa_en.grp_subs_beg_off);
    const uint8_t *const *send = *(const uint8_t *const *const *)(g + fa_en.grp_subs_end_off);
    if (sbeg >= send) return NULL;
    void *net0 = NULL;
    for (const uint8_t *const *sp = sbeg; sp < send; sp++) {
        const uint8_t *sn = *sp;
        if (!sn) return NULL;
        void *np = *(void *const *)(sn + fa_en.sub_parent_off);
        if (!np) return NULL;
        if (!net0) net0 = np;
        else if (np != net0) return NULL;
    }
    return net0;
}

static EnLazyEntry *en_lazy_slot(void *g) {
    if (fa_atomic_load_i32_relaxed(&en_lazy_dirty) && fa_atomic_xchg_i32(&en_lazy_dirty, 0))
        ++en_lazy_generation;
    return &en_lazy_table[en_sp_hash(g) & 2047U];
}

static int en_lazy_same(const EnLazyEntry *e, const EnWinDesc *d) {
    return e->d.g == d->g && e->generation == en_lazy_generation &&
           e->d.beg == d->beg && e->d.end == d->end &&
           e->d.drain_bits == d->drain_bits && e->d.limit_bits == d->limit_bits &&
           e->id == *(const uint16_t *)((uint8_t *)d->g + fa_en.stats_id_off);
}

static int en_lazy_gd(void *g, double *sum) {
    EnLazyEntry *e = en_lazy_slot(g);
    EnWinDesc d;
    if (!en_win_fill_desc(g, &d) || !en_lazy_beacon(&d) || !en_lazy_unique_net(g)) {
        if (e->d.g == g) e->d.g = NULL;
        return 0;
    }
    int hit = en_lazy_same(e, &d) && !e->pending;
    if (!hit || cfg_en_lazy == 2) {
        EnWinRes r;
        fa_esg_gd_scan_pure(&d, NULL, 1, 0, &r);
        int full = 1;
        for (const uint8_t *p = d.beg; p < d.end; p += 48) {
            const uint8_t *buf = p + fa_en.src_buf_off;
            if (memcmp(buf, buf + 8, 8)) { full = 0; break; }
        }
        if (hit) {
            ++en_lazy_checks;
            if (!full || memcmp(&r.sum, &e->sum, 8)) {
                ++en_lazy_mismatches;
                e->d.g = NULL;
                return 0;
            }
        }
        if (!full) {
            e->d.g = NULL;
            *sum = r.sum;
            return 1; // ordinary useDemand will refill the buffers
        }
        e->d = d;
        e->generation = en_lazy_generation;
        e->id = *(const uint16_t *)((uint8_t *)g + fa_en.stats_id_off);
        e->sum = r.sum;
    }
    if (hit && FA_STATS_DETAIL) ++en_lazy_hits;
    e->pending = hit ? 1 : 2;
    *sum = e->sum;
    return 1;
}

static int en_lazy_ud(void *g, double factor, void *stats) {
    EnLazyEntry *e = en_lazy_slot(g);
    if (e->d.g != g) return 0;
    EnWinDesc d;
    if (!e->pending || !fa_en_is_one(factor) || !en_win_fill_desc(g, &d) ||
        !en_lazy_same(e, &d)) {
        e->d.g = NULL;
        return 0;
    }
    if (e->pending == 2 && FA_STATS_DETAIL) ++en_lazy_promotions;
    e->pending = 0;
    *((uint8_t *)g + fa_en.drain_applied_off) = 1;
    en_record_usage((uint8_t *)g, factor, stats);
    return 1;
}
