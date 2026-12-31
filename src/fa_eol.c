// ============================================================================
// Auto-Scanned Synchronous Main-Thread EOL Inner-Loop Prefetcher (FA_EOL_OPT)
// Windows x64 port:
//   1 = classic 6-list AMAC bridges (Inserter, Assembler, Furnace, Lab, Asteroid, Projectile)
//   2 = 8-list AMAC bridges (+ AsteroidCollector, Radar)
//   3 = 8-list AMAC bridges with deeper lookahead (children at n2, body at n3, node at n4)
// FA_EOL_MASK = optional bitmask override (decimal or 0x hex, bits 0..7)
//
// Important Windows ABI detail:
//   MSVC Entity::update() takes UpdatableEntity* (node - 8), NOT Entity* (node - 0xb8/-0x88).
//   Prefetch base `e` is still Entity* (node - 0xb8 or -0x88 for Projectile).
// ============================================================================

typedef struct {
    uintptr_t entry_addr;
    uintptr_t exit_addr;
    uint8_t   valid;
    uint8_t   kind; // 0 = inlined-6 (rbx/r12/edi), 1 = lab (rsi/r14/ebp), 2 = asteroid (rsi/r12/r13d)
} FaEolBridge;

typedef void (__cdecl *eol_ent_upd_fn)(void *);

static inline void eol_pf_es(const uint8_t *es) {
    if (es) {
        _mm_prefetch((const char *)(es + 0x00), _MM_HINT_T0);
        _mm_prefetch((const char *)(es + 0x40), _MM_HINT_T0);
    }
}

static inline void eol_pf_cb(const uint8_t *cb) {
    if (cb) _mm_prefetch((const char *)(cb + 0x1c0), _MM_HINT_T0);
}

// A prologue alone cannot identify a list. Require a complete loop with
// the right iterator store, entity adjustment, prefetch count and back edge.
static int eol_check_loop(const uint8_t *code, size_t len, uintptr_t base, unsigned kind,
                          uintptr_t *target, unsigned *lines, unsigned *entity_off) {
    // Load next, compute node - 8, store next in the mutable iterator,
    // conditionally clear the receiver and increment the list counter.
    static const char *const starts[] = {
        "\x48\x8b\x08\x48\x8d\x50\xf8\x48\x85\xc0\x49\x89\x0c\x24\x49\x0f\x44\xd7\xff\xc7",
        "\x48\x8b\x08\x48\x8d\x78\xf8\x48\x85\xc0\x49\x89\x0e\x49\x0f\x44\xff\xff\xc5",
        "\x48\x8b\x08\x48\x8d\x78\xf8\x48\x85\xc0\x49\x89\x0c\x24\x49\x0f\x44\xfe\x41\xff\xc5"
    };
    if (kind >= 3) return 0;
    const char *start = starts[kind];
    size_t start_len = strlen(start);
    // Projectile borrows r13 for the null receiver. Its reload is redundant
    // in the bridge because the Win64 callee preserves the incoming r13.
    if (!kind && len >= 8 && !memcmp(code, "\x4c\x8b\xee", 3)) {
        if (memcmp(code + len - 4, "\x4c\x8b\x6d\x40", 4)) return 0;
        len -= 4;
    }
    size_t loop = len;
    int back = 0, prefetch = 0;
    unsigned calls = 0, virtuals = 0;
    *lines = *entity_off = 0;
    *target = 0;
    for (size_t pos = 0; pos < len; ) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || !ins.len || ins.is_ret) return 0;
        size_t next = pos + ins.len;
        if (len - pos >= start_len && !memcmp(code + pos, start, start_len)) loop = pos;
        if (ins.op_class == 1 && ins.op == 0xb9 && ins.len == 5 && !prefetch)
            *lines = fa_read_u32(code + pos + 1);
        if (!prefetch && ins.op_class == 1 && (ins.op == 0x05 || ins.op == 0x83) &&
            ins.has_imm && ins.imm < 0 && (ins.op == 0x05 || (ins.rm == 0 && ins.reg == 0)))
            *entity_off = 0U - (uint32_t)ins.imm;
        if (ins.op_class == 2 && ins.op == 0x18 && ins.reg == 1 && ins.mem_base == 0) prefetch++;
        if (ins.op_class == 1 && ins.op == 0xe8) {
            if (!prefetch) return 0;
            uintptr_t callee = base + next + ins.imm;
            if (!calls++) *target = callee;
        } else if (ins.op_class == 1 && ins.op == 0xff && ins.reg == 2) {
            if (kind != 1 && (ins.mem_base != 0 || ins.disp != 0x30)) return 0;
            virtuals++;
        } else if (ins.is_branch) {
            if (!ins.has_imm || next + ins.imm > len) return 0;
            if (loop < len && next + ins.imm == loop &&
                ((ins.op_class == 1 && ins.op == 0x75) || (ins.op_class == 2 && ins.op == 0x85))) {
                if (!kind && next != len) return 0;
                back++;
            }
        }
        pos = next;
    }
    if (back != 1 || prefetch != 1 || !*lines) return 0;
    if (kind == 1) return calls == 2 && virtuals == 2 && *lines == 10;
    if (kind == 2) return calls == 5 && !virtuals && *lines == 4;
    return calls + virtuals == 1 && len >= 9 &&
           !memcmp(code + len - 9, "\x49\x8b\x04\x24\x48\x3b\xc3\x75", 8);
}

static int fa_eol_find_bridges_in_eol(const uint8_t *code, size_t len, uintptr_t base,
                                      const FaEolSyms *syms, FaEolBridge out[EOL_NUM_BRIDGES]) {
    // 48 8b 03 41 8b ff 49 89 04 24 48 3b c3 74 <rel8>
    static const uint8_t inl_pat[14] = {
        0x48, 0x8b, 0x03, 0x41, 0x8b, 0xff, 0x49, 0x89, 0x04, 0x24, 0x48, 0x3b, 0xc3, 0x74
    };
    int found = 0;
    static const unsigned expected_lines[] = {11, 13, 13, 10, 4, 10, 7, 6};
    for (size_t off = 0; off + 32U <= len; off++) {
        if (memcmp(code + off, inl_pat, 14) != 0) continue;
        int8_t d8 = (int8_t)code[off + 14U];
        if (d8 <= 32) continue;
        uintptr_t exit_addr = base + off + 15U + (uintptr_t)(intptr_t)d8;
        size_t exit_off = (size_t)(exit_addr - base);
        if (exit_off >= len) continue;

        uintptr_t call_target;
        unsigned lines, entity_off;
        size_t body = off + 15U;
        if (!eol_check_loop(code + body, exit_off - body, base + body, 0,
                            &call_target, &lines, &entity_off)) continue;

        int idx = -1;
        if (syms->inserter_upd && call_target == syms->inserter_upd) {
            idx = EOL_IDX_INSERTER;
        } else if (!call_target) {
            idx = EOL_IDX_ASSEMBLER;
        } else if (syms->crafting_upd && call_target == syms->crafting_upd) {
            idx = EOL_IDX_FURNACE;
        } else if (syms->projectile_upd && call_target == syms->projectile_upd) {
            idx = EOL_IDX_PROJECTILE;
        } else if (syms->acoll_upd && call_target == syms->acoll_upd) {
            idx = EOL_IDX_ACOLL;
        } else if (syms->radar_upd && call_target == syms->radar_upd) {
            idx = EOL_IDX_RADAR;
        }
        if (idx >= 0 && lines == expected_lines[idx] &&
            entity_off == (idx == EOL_IDX_PROJECTILE ? 0x80U : 0xb0U)) {
            if (out[idx].valid) return -1;
            out[idx].entry_addr = base + off;
            out[idx].exit_addr  = exit_addr;
            out[idx].valid      = 1U;
            out[idx].kind       = 0U;
            found++;
        }
    }
    return found;
}

static int fa_eol_find_helper_bridge(const uint8_t *code, size_t len, uintptr_t base,
                                     const uint8_t *pat, size_t pat_len, uint8_t kind,
                                     uintptr_t expected, FaEolBridge *out) {
    if (!code || len < pat_len + 8U) return 0;
    for (size_t off = 0; off + pat_len + 4U <= len; off++) {
        if (memcmp(code + off, pat, pat_len) != 0) continue;
        int32_t d32 = (int32_t)fa_read_u32(code + off + pat_len);
        uintptr_t exit_addr = base + off + pat_len + 4U + (uintptr_t)(intptr_t)d32;
        if (exit_addr <= base + off + pat_len + 16U || exit_addr >= base + len) continue;
        size_t body = off + pat_len + 4U;
        uintptr_t target;
        unsigned lines, entity_off;
        if (!eol_check_loop(code + body, exit_addr - (base + body), base + body,
                            kind, &target, &lines, &entity_off) || target != expected) continue;
        out->entry_addr = base + off;
        out->exit_addr  = exit_addr;
        out->valid      = 1U;
        out->kind       = kind;
        return 1;
    }
    return 0;
}

static int fa_eol_find_bridges(const FaEolInfo *info, const FaEolSyms *syms,
                               FaEolBridge out[EOL_NUM_BRIDGES]) {
    memset(out, 0, sizeof(FaEolBridge) * EOL_NUM_BRIDGES);
    if (!info || !info->addr || !syms) return 0;
    int n = fa_eol_find_bridges_in_eol((const uint8_t *)info->addr, info->func_len,
                                       info->addr, syms, out);
    if (n < 0) return 0;
    // Lab helper: 48 8b 06 45 33 ff 49 89 06 41 8b ef 48 3b c6 0f 84 <rel32>
    static const uint8_t lab_pat[17] = {
        0x48, 0x8b, 0x06, 0x45, 0x33, 0xff, 0x49, 0x89, 0x06,
        0x41, 0x8b, 0xef, 0x48, 0x3b, 0xc6, 0x0f, 0x84
    };
    if (info->lab_helper_addr && info->lab_helper_len >= 64U) {
        n += fa_eol_find_helper_bridge((const uint8_t *)info->lab_helper_addr, info->lab_helper_len,
                                       info->lab_helper_addr, lab_pat, sizeof(lab_pat), 1U,
                                       syms->lab_perf, &out[EOL_IDX_LAB]);
    }
    // Asteroid helper: 48 8b 06 45 33 f6 49 89 04 24 45 8b ee 0f 57 f6 48 3b c6 0f 84 <rel32>
    static const uint8_t ast_pat[21] = {
        0x48, 0x8b, 0x06, 0x45, 0x33, 0xf6, 0x49, 0x89, 0x04, 0x24,
        0x45, 0x8b, 0xee, 0x0f, 0x57, 0xf6, 0x48, 0x3b, 0xc6, 0x0f, 0x84
    };
    if (info->ast_helper_addr && info->ast_helper_len >= 64U) {
        n += fa_eol_find_helper_bridge((const uint8_t *)info->ast_helper_addr, info->ast_helper_len,
                                       info->ast_helper_addr, ast_pat, sizeof(ast_pat), 2U,
                                       syms->ast_check_fn, &out[EOL_IDX_ASTEROID]);
    }
    return n;
}

// ----------------------------------------------------------------------------
// AMAC Prefetch Loops (node_off = 0xb8, Projectile = 0x88; Win64 this = cur - 8)
// ----------------------------------------------------------------------------
static int eol_win_active;
static struct {
    uintptr_t belt, ugb, split, cont, logi, asmb, furn, silo;
} eol_win_vts;

// Inserter::update tests flags & 4 and heldStack.count < liveStackSize.
// NotifiableTargeter and DropTarget both store the Entity* at +8.
FA_INLINE void eol_pf_ins_body(const uint8_t *e) {
    fa_prefetch_t0(e + 0x040);
    fa_prefetch_t0(e + 0x0c0);
    fa_prefetch_t0(e + 0x140);
    fa_prefetch_t0(e + 0x180);
    fa_prefetch_t0(e + 0x1c0);
    fa_prefetch_t0(e + 0x200);
    fa_prefetch_t0(e + 0x240);
    fa_prefetch_t0(e + 0x280);
}

FA_INLINE void eol_pf_ins_1hop_state(const uint8_t *e) {
    uint16_t flg = 0;
    memcpy(&flg, e + 0x1c4, 2);
    uint32_t cnt = fa_read_u32(e + 0x150);
    uint8_t  lsz = e[0x21a];
    eol_pf_es((const uint8_t *)(uintptr_t)fa_read_u64(e + 0x258));
    if ((flg & 0x04U) && cnt < (uint32_t)lsz) {
        eol_pf_cb((const uint8_t *)(uintptr_t)fa_read_u64(e + 0x260));
        const uint8_t *tgt = (const uint8_t *)(uintptr_t)fa_read_u64(e + 0x198);
        if (tgt) {
            fa_prefetch_t0(tgt + 0x000);
            fa_prefetch_t0(tgt + 0x0c0);
            fa_prefetch_t0(tgt + ((flg & 0x10U) ? 0x100 : 0x140));
        }
    } else {
        const uint8_t *tgt = (const uint8_t *)(uintptr_t)fa_read_u64(e + 0x1d0);
        if (tgt) {
            fa_prefetch_t0(tgt + 0x000);
            fa_prefetch_t0(tgt + 0x0c0);
            fa_prefetch_t0(tgt + 0x100);
            fa_prefetch_t0(tgt + 0x140);
        }
    }
}

FA_INLINE void eol_second_hop(const uint8_t *e) {
    uint16_t flg = 0;
    memcpy(&flg, e + 0x1c4, 2);
    uint32_t cnt = fa_read_u32(e + 0x150);
    uint8_t  lsz = e[0x21a];
    int is_pickup = ((flg & 0x04U) != 0U) && (cnt < (uint32_t)lsz);
    const uint8_t *t = (const uint8_t *)(uintptr_t)fa_read_u64(e + (is_pickup ? 0x198 : 0x1d0));
    if (!t) return;
    // Primary Targetable vptr, never the secondary UpdatableEntity.
    uintptr_t vt = (uintptr_t)fa_read_u64(t);
    if (!vt) return;
    if (vt == eol_win_vts.belt || vt == eol_win_vts.ugb || vt == eol_win_vts.split) {
        // TransportBelt, UndergroundBelt, Splitter. Connector::line at +16.
        const uint8_t *tl0 = (const uint8_t *)(uintptr_t)fa_read_u64(t + 0xe8);
        const uint8_t *tl1 = (const uint8_t *)(uintptr_t)fa_read_u64(t + 0x110);
        if (tl0) fa_prefetch_t0(tl0 + 0x40);
        if (tl1 && tl1 != tl0) fa_prefetch_t0(tl1 + 0x40);
    } else if (vt == eol_win_vts.cont || vt == eol_win_vts.logi) {
        // ContainerEntity, LogisticContainer.
        const uint8_t *inv = (const uint8_t *)(uintptr_t)fa_read_u64(t + 0xe8);
        if (inv) fa_prefetch_t0(inv);
    } else if (vt == eol_win_vts.asmb || vt == eol_win_vts.furn || vt == eol_win_vts.silo) {
        // Assembler, furnace and rocket silo result/source inventory.
        const void *data = (const void *)(uintptr_t)fa_read_u64(t + (is_pickup ? 0x178 : 0x150));
        if (data) fa_prefetch_t0(data);
    }
}

static uint32_t __cdecl fa_eol_inserter_window(void *sent, void **it) {
    eol_ent_upd_fn update = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    if (FA_UNLIKELY(cfg_eol_sort > 0)) eol_sort_maybe(sent, EOL_IDX_INSERTER, 0xb8U);
    void *cur = *(void *const *)sent;
    *it = cur;
    uint32_t count = 0;

    void *w1 = (cur && cur != sent) ? *(void *const *)cur : sent;
    void *w2 = (w1  && w1  != sent) ? *(void *const *)w1  : sent;
    void *w3 = (w2  && w2  != sent) ? *(void *const *)w2  : sent;
    void *w4 = (w3  && w3  != sent) ? *(void *const *)w3  : sent;

    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *it = n1;
        if (FA_UNLIKELY(n1 != w1)) {
            w1 = n1;
            w2 = (w1 && w1 != sent) ? *(void *const *)w1 : sent;
            w3 = (w2 && w2 != sent) ? *(void *const *)w2 : sent;
            w4 = (w3 && w3 != sent) ? *(void *const *)w3 : sent;
        }
        void *w_new = (w4 && w4 != sent) ? *(void *const *)w4 : sent;
        if (w_new && w_new != sent) fa_prefetch_t0(w_new);

        if (w3 && w3 != sent) eol_pf_ins_body((const uint8_t *)w3 - 0xb8);
        if (w2 && w2 != sent) eol_pf_ins_1hop_state((const uint8_t *)w2 - 0xb8);
        if (w1 && w1 != sent) eol_second_hop((const uint8_t *)w1 - 0xb8);

        update((uint8_t *)cur - 8);
        cur = *it;
        count++;

        w1 = w2;
        w2 = w3;
        w3 = w4;
        w4 = w_new;
    }
    return count;
}

static inline uint32_t eol_inserter_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
    if (FA_UNLIKELY(cfg_eol_sort > 0)) eol_sort_maybe(sent, EOL_IDX_INSERTER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x258));
                eol_pf_cb(*(const uint8_t *const *)(e1 + 0x260));
                _mm_prefetch(*(const char *const *)(e1 + 0x1d0), _MM_HINT_T0);
                _mm_prefetch(*(const char *const *)(e1 + 0x198), _MM_HINT_T0);
                _mm_prefetch(*(const char *const *)(e1 + 0x1f8), _MM_HINT_T0);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    _mm_prefetch((const char *)(e2 + 0x040), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x140), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x180), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x1c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x240), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x280), _MM_HINT_T0);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) _mm_prefetch((const char *)n3, _MM_HINT_T0);
                } else {
                    _mm_prefetch((const char *)(e1 + 0x040), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e1 + 0x180), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e1 + 0x240), _MM_HINT_T0);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x258));
                eol_pf_cb(*(const uint8_t *const *)(ec + 0x260));
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        _mm_prefetch((const char *)(e3 + 0x040), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x140), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x180), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x1c0), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x240), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x280), _MM_HINT_T0);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) _mm_prefetch((const char *)n4, _MM_HINT_T0);
                    }
                }
            }
        }
        upd((uint8_t *)cur - 8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t __cdecl fa_eol_inserter_d2(void *s, void **it) { return eol_inserter_impl(s, it, 0); }
static uint32_t __cdecl fa_eol_inserter_d3(void *s, void **it) { return eol_inserter_impl(s, it, 1); }

static inline uint32_t eol_assembler_impl(void *sent, void **iter_ptr, int deep) {
    if (FA_UNLIKELY(cfg_eol_sort > 0)) eol_sort_maybe(sent, EOL_IDX_ASSEMBLER, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
                _mm_prefetch(*(const char *const *)(e1 + 0x150), _MM_HINT_T0);
                _mm_prefetch(*(const char *const *)(e1 + 0x178), _MM_HINT_T0);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    _mm_prefetch((const char *)(e2 + 0x000), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x040), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x0c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x140), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x1c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x240), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x280), _MM_HINT_T0);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) _mm_prefetch((const char *)n3, _MM_HINT_T0);
                } else {
                    _mm_prefetch((const char *)(e1 + 0x000), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e1 + 0x140), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e1 + 0x240), _MM_HINT_T0);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x1f0));
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        _mm_prefetch((const char *)(e3 + 0x000), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x040), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x0c0), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x140), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x1c0), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x240), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x280), _MM_HINT_T0);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) _mm_prefetch((const char *)n4, _MM_HINT_T0);
                    }
                }
            }
        }
        uint8_t *upd_this = (uint8_t *)cur - 8;
        const eol_ent_upd_fn *vt = *(const eol_ent_upd_fn *const *)upd_this;
        vt[6](upd_this);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t __cdecl fa_eol_assembler_d2(void *s, void **it) { return eol_assembler_impl(s, it, 0); }
static uint32_t __cdecl fa_eol_assembler_d3(void *s, void **it) { return eol_assembler_impl(s, it, 1); }

static inline uint32_t eol_furnace_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.crafting_upd;
    if (FA_UNLIKELY(cfg_eol_sort > 0)) eol_sort_maybe(sent, EOL_IDX_FURNACE, 0xb8U);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            const uint8_t *e1 = (const uint8_t *)n1 - 0xb8;
            if (!deep) {
                eol_pf_es(*(const uint8_t *const *)(e1 + 0x1f0));
                _mm_prefetch(*(const char *const *)(e1 + 0x150), _MM_HINT_T0);
                _mm_prefetch(*(const char *const *)(e1 + 0x178), _MM_HINT_T0);
                if (n2 != sent) {
                    const uint8_t *e2 = (const uint8_t *)n2 - 0xb8;
                    _mm_prefetch((const char *)(e2 + 0x000), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x040), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x0c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x140), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x1c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x240), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x280), _MM_HINT_T0);
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) _mm_prefetch((const char *)n3, _MM_HINT_T0);
                } else {
                    _mm_prefetch((const char *)(e1 + 0x000), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e1 + 0x140), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e1 + 0x240), _MM_HINT_T0);
                }
            } else {
                const uint8_t *ec = (n2 != sent) ? ((const uint8_t *)n2 - 0xb8) : e1;
                eol_pf_es(*(const uint8_t *const *)(ec + 0x1f0));
                if (n2 != sent) {
                    void *n3 = *(void *const *)n2;
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - 0xb8;
                        _mm_prefetch((const char *)(e3 + 0x000), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x040), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x0c0), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x140), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x1c0), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x240), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x280), _MM_HINT_T0);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) _mm_prefetch((const char *)n4, _MM_HINT_T0);
                    }
                }
            }
        }
        upd((uint8_t *)cur - 8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t __cdecl fa_eol_furnace_d2(void *s, void **it) { return eol_furnace_impl(s, it, 0); }
static uint32_t __cdecl fa_eol_furnace_d3(void *s, void **it) { return eol_furnace_impl(s, it, 1); }

static inline uint32_t eol_simple_impl(void *sent, void **iter_ptr, eol_ent_upd_fn upd,
                                       int eol_idx, size_t node_off, int deep) {
    if (FA_UNLIKELY(cfg_eol_sort > 0)) eol_sort_maybe(sent, eol_idx, (uint32_t)node_off);
    void *cur = *(void *const *)sent;
    *iter_ptr = cur;
    uint32_t count = 0;
    while (cur != sent) {
        void *n1 = *(void *const *)cur;
        *iter_ptr = n1;
        if (n1 != sent) {
            void *n2 = *(void *const *)n1;
            if (n2 != sent) {
                void *n3 = *(void *const *)n2;
                if (!deep) {
                    const uint8_t *e2 = (const uint8_t *)n2 - node_off;
                    _mm_prefetch((const char *)(e2 + 0x040), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x0c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x100), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e2 + 0x140), _MM_HINT_T0);
                    if (n3 != sent) {
                        const uint8_t *e3 = (const uint8_t *)n3 - node_off;
                        _mm_prefetch((const char *)n3, _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x040), _MM_HINT_T0);
                        _mm_prefetch((const char *)(e3 + 0x0c0), _MM_HINT_T0);
                        void *n4 = *(void *const *)n3;
                        if (n4 != sent) _mm_prefetch((const char *)n4, _MM_HINT_T0);
                    }
                } else if (n3 != sent) {
                    const uint8_t *e3 = (const uint8_t *)n3 - node_off;
                    _mm_prefetch((const char *)(e3 + 0x040), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e3 + 0x0c0), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e3 + 0x100), _MM_HINT_T0);
                    _mm_prefetch((const char *)(e3 + 0x140), _MM_HINT_T0);
                    void *n4 = *(void *const *)n3;
                    if (n4 != sent) _mm_prefetch((const char *)n4, _MM_HINT_T0);
                }
            } else {
                const uint8_t *e1 = (const uint8_t *)n1 - node_off;
                _mm_prefetch((const char *)(e1 + 0x040), _MM_HINT_T0);
                _mm_prefetch((const char *)(e1 + 0x0c0), _MM_HINT_T0);
            }
        }
        upd((uint8_t *)cur - 8);
        cur = *iter_ptr;
        count++;
    }
    return count;
}

static uint32_t __cdecl fa_eol_lab_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.lab_upd, EOL_IDX_LAB, 0xb8, 0); }
static uint32_t __cdecl fa_eol_lab_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.lab_upd, EOL_IDX_LAB, 0xb8, 1); }
static uint32_t __cdecl fa_eol_asteroid_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.asteroid_upd, EOL_IDX_ASTEROID, 0xb8, 0); }
static uint32_t __cdecl fa_eol_asteroid_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.asteroid_upd, EOL_IDX_ASTEROID, 0xb8, 1); }
static uint32_t __cdecl fa_eol_projectile_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.projectile_upd, EOL_IDX_PROJECTILE, 0x88, 0); }
static uint32_t __cdecl fa_eol_projectile_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.projectile_upd, EOL_IDX_PROJECTILE, 0x88, 1); }
static uint32_t __cdecl fa_eol_acoll_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.acoll_upd, EOL_IDX_ACOLL, 0xb8, 0); }
static uint32_t __cdecl fa_eol_acoll_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.acoll_upd, EOL_IDX_ACOLL, 0xb8, 1); }
static uint32_t __cdecl fa_eol_radar_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.radar_upd, EOL_IDX_RADAR, 0xb8, 0); }
static uint32_t __cdecl fa_eol_radar_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.radar_upd, EOL_IDX_RADAR, 0xb8, 1); }

static void build_eol_bridge(const FaEolBridge *b, void *c_loop_fn, uint8_t *br) {
    size_t o = 0;
    // Win64 ABI: sub rsp, 0x20; mov rcx, sent; mov rdx, iter; movabs rax, fn; call rax; add rsp, 0x20
    if (b->kind == 2U) {
        // Asteroid helper expects xmm6 = 0.0 on exit
        br[o++] = 0x0f; br[o++] = 0x57; br[o++] = 0xf6; // xorps xmm6, xmm6
    }
    br[o++] = 0x48; br[o++] = 0x83; br[o++] = 0xec; br[o++] = 0x20;
    if (b->kind == 0U) {
        // rcx = rbx, rdx = r12
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xd9;
        br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xe2;
    } else if (b->kind == 1U) {
        // rcx = rsi, rdx = r14
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xf1;
        br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xf2;
    } else {
        // rcx = rsi, rdx = r12
        br[o++] = 0x48; br[o++] = 0x89; br[o++] = 0xf1;
        br[o++] = 0x4c; br[o++] = 0x89; br[o++] = 0xe2;
    }
    br[o++] = 0x48; br[o++] = 0xb8;
    uint64_t fn = (uint64_t)(uintptr_t)c_loop_fn;
    memcpy(br + o, &fn, 8); o += 8;
    br[o++] = 0xff; br[o++] = 0xd0; // call rax
    br[o++] = 0x48; br[o++] = 0x83; br[o++] = 0xc4; br[o++] = 0x20;
    if (b->kind == 0U) {
        br[o++] = 0x89; br[o++] = 0xc7; // mov edi, eax
    } else if (b->kind == 1U) {
        br[o++] = 0x89; br[o++] = 0xc5; // mov ebp, eax
        br[o++] = 0x45; br[o++] = 0x31; br[o++] = 0xff; // xor r15d, r15d
    } else {
        br[o++] = 0x41; br[o++] = 0x89; br[o++] = 0xc5; // mov r13d, eax
    }
    br[o++] = 0xff; br[o++] = 0x25; br[o++] = 0; br[o++] = 0; br[o++] = 0; br[o++] = 0;
    uint64_t ex = (uint64_t)b->exit_addr;
    memcpy(br + o, &ex, 8);

}

static void install_eol_opt_detours(void) {
    if (cfg_eol_opt <= 0 || eol_opt_count > 0) return;
    if (!exe_func_count || !discover_eol(&fa_eol, &fa_eol_syms) || !fa_eol.valid) {
        static const char msg[] = "[FA-WIN] warn: FA_EOL_OPT has no effect, EntityOrderList::update not supported\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }
    FaEolBridge br[EOL_NUM_BRIDGES];
    if (fa_eol_find_bridges(&fa_eol, &fa_eol_syms, br) <= 0) return;

    int mask = (cfg_eol_mask > 0) ? cfg_eol_mask : ((cfg_eol_opt == 1) ? 0x3f : 0xff);
    int deep = (cfg_eol_opt >= 3);
    int steam = (fa_2128 == FA_2128_STEAM);
    uintptr_t ins_upd_rva = steam ? 0x48f820U : 0x494310U;
    int window = cfg_eol_win == 4 && !deep && (mask & 1) && fa_2128 &&
                 fa_eol_syms.inserter_upd == exe_base + ins_upd_rva;
    if (window) {
        eol_win_vts.belt  = exe_base + (steam ? 0x22a6fc0U : 0x22a4ed8U);
        eol_win_vts.ugb   = exe_base + (steam ? 0x22169d0U : 0x2213c08U);
        eol_win_vts.split = exe_base + (steam ? 0x20e26a8U : 0x20e1d48U);
        eol_win_vts.cont  = exe_base + (steam ? 0x2038f50U : 0x203e7e0U);
        eol_win_vts.logi  = exe_base + (steam ? 0x2143300U : 0x21429d8U);
        eol_win_vts.asmb  = exe_base + (steam ? 0x21b77c8U : 0x21b4128U);
        eol_win_vts.furn  = exe_base + (steam ? 0x207b430U : 0x2080a80U);
        eol_win_vts.silo  = exe_base + (steam ? 0x229a5e8U : 0x22986d8U);
    }
    void *fns_d2[EOL_NUM_BRIDGES] = {
        (void *)(uintptr_t)(window ? fa_eol_inserter_window : fa_eol_inserter_d2),
        (void *)(uintptr_t)fa_eol_assembler_d2,
        (void *)(uintptr_t)fa_eol_furnace_d2,
        (void *)(uintptr_t)fa_eol_lab_d2,
        (void *)(uintptr_t)fa_eol_asteroid_d2,
        (void *)(uintptr_t)fa_eol_projectile_d2,
        (void *)(uintptr_t)fa_eol_acoll_d2,
        (void *)(uintptr_t)fa_eol_radar_d2
    };
    void *fns_d3[EOL_NUM_BRIDGES] = {
        (void *)(uintptr_t)fa_eol_inserter_d3,
        (void *)(uintptr_t)fa_eol_assembler_d3,
        (void *)(uintptr_t)fa_eol_furnace_d3,
        (void *)(uintptr_t)fa_eol_lab_d3,
        (void *)(uintptr_t)fa_eol_asteroid_d3,
        (void *)(uintptr_t)fa_eol_projectile_d3,
        (void *)(uintptr_t)fa_eol_acoll_d3,
        (void *)(uintptr_t)fa_eol_radar_d3
    };
    uint8_t *page = fa_alloc_exec_page(fa_eol.addr, 4096);
    if (!page) return;
    FaPatch patches[EOL_NUM_BRIDGES];
    int count = 0;
    for (int i = 0; i < EOL_NUM_BRIDGES; i++) {
        if (!(mask & (1 << i))) continue;
        if (!br[i].valid) goto fail;
        uint8_t *stub = page + i * 64;
        build_eol_bridge(&br[i], deep ? fns_d3[i] : fns_d2[i], stub);
        patches[count++] = fa_jump_patch(br[i].entry_addr, (uintptr_t)stub);
    }
    FaPatch load_patch;
    int hook_load = 0;
    if (fa_2128 && cfg_eol_sort > 0 && !cbm_load_reset_hooked) {
        uint32_t load_rva = cb_skip_inval_rva_2128(FA_CB_SKIP_CBM_LOAD_RVA);
        if (load_rva) {
            uintptr_t load_addr = exe_base + load_rva;
            uint8_t *load_slot = page + (size_t)EOL_NUM_BRIDGES * 64U;
            intptr_t rel5 = (intptr_t)(uintptr_t)load_slot - (intptr_t)(load_addr + 5U);
            int use_rel5 = (rel5 >= INT32_MIN && rel5 <= INT32_MAX);
            if (cb_skip_emit_inval_stub(load_addr, FA_CB_SKIP_CBM_LOAD_LEN, load_slot, 96U,
                                        (uint64_t)(uintptr_t)&eol_sort_reset_pending, 0ULL,
                                        use_rel5 ? 5U : 14U) > 0) {
                memset(&load_patch, 0, sizeof(load_patch));
                load_patch.addr = load_addr;
                load_patch.data = 0;
                if (use_rel5) {
                    int32_t d = (int32_t)rel5;
                    load_patch.bytes[0] = 0xe9;
                    memcpy(load_patch.bytes + 1, &d, 4);
                    load_patch.size = 5;
                } else {
                    load_patch = fa_jump_patch(load_addr, (uintptr_t)load_slot);
                }
                hook_load = 1;
            }
        }
    }
    if (fa_seal_code(page, 4096) && fa_apply_patches(patches, count)) {
        eol_opt_count = count;
        eol_win_active = window;
        if (hook_load && fa_apply_patches(&load_patch, 1)) cbm_load_reset_hooked = 1;
        if (fa_2128 && cfg_eol_sort > 0) {
            fa_eol_pos.pos_x_off     = 0x50U;
            fa_eol_pos.pos_y_off     = 0x54U;
            fa_eol_pos.unit_num_off  = 0xa0U;
            fa_eol_pos.valid         = 1U;
            fa_eol_pos.ins_tgt_valid = (fa_eol_syms.inserter_upd == exe_base + ins_upd_rva) ? 1U : 0U;
        }
        return;
    }
fail:
    VirtualFree(page, 0, MEM_RELEASE);
}
