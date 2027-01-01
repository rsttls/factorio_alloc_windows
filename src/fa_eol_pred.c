// ============================================================================
// Order-predicted EntityOrderList prefetcher (FA_EOL_PRED)
//
// Walking an intrusive list costs one dependent cache miss per node. The live
// bridges can only look ahead by following the same links. Consecutive ticks
// visit the surviving nodes in the same order, and entities which wake up are
// linked at the front. So the order recorded on the previous tick, aligned by
// node identity instead of by index, names the nodes several visits ahead.
//
// Only lists with short updates gain from this. Inserters, crafting machines,
// asteroids, silos and towers already hide the link misses behind their updates
// and got slower (see EXPERIMENTS.md), so only thrusters and labs are covered.
//
// Recorded addresses are only ever used as prefetch hints, never dereferenced.
// The live *iter_ptr remains the sole authority on what is updated and when.
//
// Modes: 0 = off, 1 = live, 2 = live + prediction counters
// ============================================================================

enum { EOL_IDX_THRUSTER = 12 };
static int cfg_eol_pred, cfg_eol_pred_mask, eol_pred_active;
static uintptr_t thruster_update;

#define EOL_PRED_SLOTS    1024U
#define EOL_PRED_PAD      64U    // readable zero entries past the recorded end
#define EOL_PRED_SMALL    16U    // shorter lists are not worth recording
#define EOL_PRED_MIN_CAP  2048U
#define EOL_PRED_NEAR     16U
#define EOL_PRED_FAR      256U

typedef struct {
    void     *sent;
    uint32_t *prev;
    uint32_t *next;
    uint32_t  n_prev;
    uint32_t  cap;
    uint32_t  wanted;
} FaEolPredSlot;

typedef struct {
    const uint32_t *a;      // last tick's order
    uint32_t       *b;      // order being recorded
    uint32_t        na, cap;
    uint32_t        c;      // next expected index in a
    uint32_t        miss;   // consecutive visits without a match
    uint32_t        pf;     // first index in a which was not prefetched yet
} FaEolPred;

static FaEolPredSlot eol_pred_slots[EOL_PRED_SLOTS];
static uint64_t eol_pred_visits[13], eol_pred_hits[13];
static uint64_t eol_pred_ahead_ok[13];

// 8-byte granular pool offset, 0 when the node has no usable pool address
FA_INLINE uint32_t eol_pred_key(const void *node) {
    uintptr_t off = (uintptr_t)node - (uintptr_t)pool_base;
    return (off >> 35) ? 0U : (uint32_t)(off >> 3);
}

FA_INLINE const uint8_t *eol_pred_node(uint32_t key) {
    return (const uint8_t *)pool_base + ((uintptr_t)key << 3);
}

static uint32_t *eol_pred_map(uint32_t cap) {
    size_t sz = ((size_t)cap + EOL_PRED_PAD) * sizeof(uint32_t);
    return (uint32_t *)VirtualAlloc(NULL, sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

static void eol_pred_unmap(uint32_t *p, uint32_t cap) {
    (void)cap;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}

static FaEolPredSlot *eol_pred_slot(void *sent) {
    uint32_t h = (uint32_t)(((uintptr_t)sent >> 3) * 0x9E3779B1U) >> 22;
    for (uint32_t i = 0; i < 16U; i++) {
        FaEolPredSlot *s = &eol_pred_slots[(h + i) & (EOL_PRED_SLOTS - 1U)];
        void *owner = InterlockedCompareExchangePointer(&s->sent, sent, NULL);
        if (!owner || owner == sent) return s;
    }
    return NULL;
}

// 0 when this pass should not be recorded
static int eol_pred_begin(FaEolPred *p, FaEolPredSlot *s) {
    if (s->wanted < EOL_PRED_SMALL) {
        s->n_prev = 0U;
        return 0;
    }
    if (s->wanted > s->cap) {
        uint32_t cap = s->cap ? s->cap : EOL_PRED_MIN_CAP;
        while (cap < s->wanted && cap < (1U << 24)) cap *= 2U;
        uint32_t *x = eol_pred_map(cap), *y = eol_pred_map(cap);
        if (!x || !y) {
            eol_pred_unmap(x, cap);
            eol_pred_unmap(y, cap);
            return 0;
        }
        eol_pred_unmap(s->prev, s->cap);
        eol_pred_unmap(s->next, s->cap);
        s->prev = x;
        s->next = y;
        s->cap = cap;
        s->n_prev = 0U;
    }
    p->a = s->prev;
    p->b = s->next;
    p->na = s->n_prev;
    p->cap = s->cap;
    p->c = p->miss = p->pf = 0U;
    // The buffers alternate, so after an unrecorded pass the old order is stale
    if (!p->na) memset(s->prev, 0, EOL_PRED_PAD * sizeof(uint32_t));
    return 1;
}

static void eol_pred_end(const FaEolPred *p, FaEolPredSlot *s, uint32_t count) {
    uint32_t n = (count < p->cap) ? count : p->cap;
    // Whatever an earlier, longer pass left behind must not be read as order
    memset(p->b + n, 0, EOL_PRED_PAD * sizeof(uint32_t));
    uint32_t *t = s->prev;
    s->prev = s->next;
    s->next = t;
    s->n_prev = n;
}

// The expected node is not the live one. Nodes may have left since the last
// tick, so look a little ahead. A longer jump needs the live successor to agree,
// because a node relinked at the front would otherwise drag the cursor away.
static FA_NOINLINE int eol_pred_resync(FaEolPred *p, uint32_t key, uint32_t succ) {
    // Woken entities form long runs at the front, search far only now and then
    uint32_t w = ((p->miss & 7U) != 7U) ? EOL_PRED_NEAR : EOL_PRED_FAR;
    const uint32_t *a = p->a + p->c;
    if (key && p->c < p->na) {
        for (uint32_t j = 0; j < w && p->c + j < p->na; j += 16U) {
            uint32_t m = 0;
            for (uint32_t i = 0; i < 16U; i++) m |= (uint32_t)(a[j + i] == key) << i;
            if (!m) continue;
            uint32_t d = j + (uint32_t)fa_ctz64(m);
            if (d <= 4U || (succ && (a[d + 1U] == succ || a[d + 2U] == succ))) {
                p->c += d + 1U;
                p->miss = 0U;
                return 1;
            }
            break;
        }
    }
    p->miss++;
    return 0;
}

// Record the visit and advance the cursor, 1 if the live node was the expected one
FA_INLINE int eol_pred_step(
    FaEolPred *p, uint32_t i, const void *cur, const void *n1) {
    uint32_t key = eol_pred_key(cur);
    if ((i < p->cap)) p->b[i] = key;
    if ((p->a[p->c] == key && key != 0U)) {
        p->c++;
        p->miss = 0U;
        return 1;
    }
    return eol_pred_resync(p, key, eol_pred_key(n1));
}

// Lines are bit n = entity + n * 64
FA_INLINE void eol_pred_lines(const uint8_t *e, uint32_t lines) {
#define EOL_PRED_L(n) do { if (lines & (1U << (n))) fa_prefetch_t0(e + (n) * 64); } while (0)
    EOL_PRED_L(0);  EOL_PRED_L(1);  EOL_PRED_L(2);  EOL_PRED_L(3);
    EOL_PRED_L(4);  EOL_PRED_L(5);  EOL_PRED_L(6);  EOL_PRED_L(7);
    EOL_PRED_L(8);  EOL_PRED_L(9);  EOL_PRED_L(10); EOL_PRED_L(11);
#undef EOL_PRED_L
}

// Same lines as the live bridges. Node links sit at +0xb8, so line 2 is always needed.
#define EOL_PRED_LN_LAB        0x01feU  // 040 080 0c0 100 140 180 1c0 200
#define EOL_PRED_LN_THRUSTER   0x0cceU  // 040 080 0c0 180 1c0 280 2c0

// The research progress has 16 bytes per science pack and is searched from its start
FA_INLINE void eol_pred_rest(const uint8_t *lab) {
    const uint8_t *p = *(const uint8_t *const *)(lab + 0x108), *end = *(const uint8_t *const *)(lab + 0x110);
    for (int i = 0; i < 4; i++) {
        if (!p || end - p <= 64) break;
        p += 64;
        fa_prefetch_t0(p);
    }
}

FA_INLINE void eol_pred_hop1(const uint8_t *e, int idx) {
    if (idx == EOL_IDX_LAB) {
        eol_pf_es(*(const uint8_t *const *)(e + 0x1a0));
        fa_prefetch_t0(*(const void *const *)(e + 0x108));
        eol_pred_rest(e);
        fa_prefetch_t0(*(const void *const *)(e + 0x128));
    } else {
        fa_prefetch_t0(*(const void *const *)(e + 0x180));
        fa_prefetch_t0(*(const void *const *)(e + 0x288));
    }
}

FA_INLINE uint32_t eol_pred_walk(
    void *sent, void **iter_ptr, int idx, uint32_t lines, int k, int stats) {
    eol_ent_upd_fn update = (eol_ent_upd_fn)(idx == EOL_IDX_LAB ? fa_eol_syms.lab_upd : thruster_update);
    FaEolPred p;
    FaEolPredSlot *slot = eol_pred_slot(sent);
    if (!slot || !eol_pred_begin(&p, slot)) {
        uint32_t n = eol_simple_impl(sent, iter_ptr, update, idx, 0xb8, 0);
        if (slot) slot->wanted = n;
        return n;
    }
    // The fallback lab loop schedules its own sort. Advance exactly once per pass.
    if ((cfg_eol_sort > 0) && idx == EOL_IDX_LAB) eol_sort_maybe(sent, idx, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        int hit = eol_pred_step(&p, count, cur, n1);
        if (hit) {
            // One node per visit in steady state, more after a jump
            uint32_t end = p.c + (uint32_t)k;
            if (p.pf < p.c) p.pf = p.c;
            while (p.pf < end) {
                uint32_t ahead = p.a[p.pf++];
                if (ahead) eol_pred_lines(eol_pred_node(ahead) - 0xb8, lines);
            }
        }
        if (stats) {
            eol_pred_visits[idx]++;
            eol_pred_hits[idx] += (uint64_t)hit;
            eol_pred_ahead_ok[idx] += (uint64_t)(n1 != sent && p.a[p.c] && p.a[p.c] == eol_pred_key(n1));
        }
        if (n1 != sent) {
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            void *n2 = *(void *const *)n1;
            if ((hit)) {
                // The bodies arrived some visits ago, so follow their pointers early
                eol_pred_hop1((n2 != sent) ? (const uint8_t *)n2 - 0xb8 : e1, idx);
            } else {
                // Unknown stretch, only the links can tell what comes next
                if (n2 != sent) {
                    eol_pred_lines((const uint8_t *)n2 - 0xb8, lines);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) fa_prefetch_t0(n3);
                }
                eol_pred_hop1(e1, idx);
            }
        }
        update((uint8_t *)cur - 8);
        cur = *iter_ptr;
        count++;
    }
    slot->wanted = count;
    eol_pred_end(&p, slot, count);
    return count;
}

static uint32_t fa_eol_lab_pred(void *s, void **it) {
    return eol_pred_walk(s, it, EOL_IDX_LAB, EOL_PRED_LN_LAB, 8, cfg_eol_pred == 2);
}

static uint32_t fa_eol_thruster_pred(void *s, void **it) {
    return eol_pred_walk(s, it, EOL_IDX_THRUSTER, EOL_PRED_LN_THRUSTER, 10, cfg_eol_pred == 2);
}
