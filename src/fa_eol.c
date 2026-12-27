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

enum {
    EOL_IDX_INSERTER   = 0,
    EOL_IDX_ASSEMBLER  = 1,
    EOL_IDX_FURNACE    = 2,
    EOL_IDX_LAB        = 3,
    EOL_IDX_ASTEROID   = 4,
    EOL_IDX_PROJECTILE = 5,
    EOL_IDX_ACOLL      = 6,
    EOL_IDX_RADAR      = 7,
    EOL_NUM_BRIDGES    = 8
};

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

static inline int eol_insn_len(const uint8_t *code, size_t max_len) {
    X86Insn ins;
    return x86_decode_insn(code, max_len, &ins) ? (int)ins.len : 0;
}

static int fa_eol_find_bridges_in_eol(const uint8_t *code, size_t len, uintptr_t base,
                                      const FaEolSyms *syms, FaEolBridge out[EOL_NUM_BRIDGES]) {
    // 48 8b 03 41 8b ff 49 89 04 24 48 3b c3 74 <rel8>
    static const uint8_t inl_pat[14] = {
        0x48, 0x8b, 0x03, 0x41, 0x8b, 0xff, 0x49, 0x89, 0x04, 0x24, 0x48, 0x3b, 0xc3, 0x74
    };
    int found = 0;
    int crafting_seen = 0;
    for (size_t off = 0; off + 32U <= len; off++) {
        if (memcmp(code + off, inl_pat, 14) != 0) continue;
        int8_t d8 = (int8_t)code[off + 14U];
        if (d8 <= 32) continue;
        uintptr_t exit_addr = base + off + 15U + (uintptr_t)(intptr_t)d8;
        size_t exit_off = (size_t)(exit_addr - base);
        if (exit_off >= len) continue;

        uintptr_t call_target = 0;
        int is_vcall_30 = 0;
        size_t p = off + 15U;
        while (p < exit_off) {
            int il = eol_insn_len(code + p, len - p);
            if (il <= 0) break;
            if (il == 5 && code[p] == 0xe8) {
                int32_t rel = (int32_t)fa_read_u32(code + p + 1);
                call_target = base + p + 5U + (uintptr_t)(intptr_t)rel;
            } else if (il == 3 && code[p] == 0xff && code[p + 1] == 0x50 && code[p + 2] == 0x30) {
                is_vcall_30 = 1;
            }
            p += (size_t)il;
        }

        int idx = -1;
        if (syms->inserter_upd && call_target == syms->inserter_upd) {
            idx = EOL_IDX_INSERTER;
        } else if (is_vcall_30 && !out[EOL_IDX_ASSEMBLER].valid && out[EOL_IDX_INSERTER].valid) {
            idx = EOL_IDX_ASSEMBLER;
        } else if (syms->crafting_upd && call_target == syms->crafting_upd) {
            if (out[EOL_IDX_ASSEMBLER].valid && !out[EOL_IDX_FURNACE].valid) {
                crafting_seen++;
                if (crafting_seen == 2) idx = EOL_IDX_FURNACE;
            }
        } else if (syms->projectile_upd && call_target == syms->projectile_upd) {
            idx = EOL_IDX_PROJECTILE;
        } else if (syms->acoll_upd && call_target == syms->acoll_upd) {
            idx = EOL_IDX_ACOLL;
        } else if (syms->radar_upd && call_target == syms->radar_upd) {
            idx = EOL_IDX_RADAR;
        }
        if (idx >= 0 && !out[idx].valid) {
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
                                     FaEolBridge *out) {
    if (!code || len < pat_len + 8U) return 0;
    for (size_t off = 0; off + pat_len + 4U <= len; off++) {
        if (memcmp(code + off, pat, pat_len) != 0) continue;
        int32_t d32 = (int32_t)fa_read_u32(code + off + pat_len);
        uintptr_t exit_addr = base + off + pat_len + 4U + (uintptr_t)(intptr_t)d32;
        if (exit_addr <= base + off + pat_len + 16U || exit_addr >= base + len) continue;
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
    // Lab helper: 48 8b 06 45 33 ff 49 89 06 41 8b ef 48 3b c6 0f 84 <rel32>
    static const uint8_t lab_pat[17] = {
        0x48, 0x8b, 0x06, 0x45, 0x33, 0xff, 0x49, 0x89, 0x06,
        0x41, 0x8b, 0xef, 0x48, 0x3b, 0xc6, 0x0f, 0x84
    };
    if (info->lab_helper_addr && info->lab_helper_len >= 64U) {
        n += fa_eol_find_helper_bridge((const uint8_t *)info->lab_helper_addr, info->lab_helper_len,
                                       info->lab_helper_addr, lab_pat, sizeof(lab_pat), 1U,
                                       &out[EOL_IDX_LAB]);
    }
    // Asteroid helper: 48 8b 06 45 33 f6 49 89 04 24 45 8b ee 0f 57 f6 48 3b c6 0f 84 <rel32>
    static const uint8_t ast_pat[21] = {
        0x48, 0x8b, 0x06, 0x45, 0x33, 0xf6, 0x49, 0x89, 0x04, 0x24,
        0x45, 0x8b, 0xee, 0x0f, 0x57, 0xf6, 0x48, 0x3b, 0xc6, 0x0f, 0x84
    };
    if (info->ast_helper_addr && info->ast_helper_len >= 64U) {
        n += fa_eol_find_helper_bridge((const uint8_t *)info->ast_helper_addr, info->ast_helper_len,
                                       info->ast_helper_addr, ast_pat, sizeof(ast_pat), 2U,
                                       &out[EOL_IDX_ASTEROID]);
    }
    return n;
}

// ----------------------------------------------------------------------------
// AMAC Prefetch Loops (node_off = 0xb8, Projectile = 0x88; Win64 this = cur - 8)
// ----------------------------------------------------------------------------
static inline uint32_t eol_inserter_impl(void *sent, void **iter_ptr, int deep) {
    eol_ent_upd_fn upd = (eol_ent_upd_fn)fa_eol_syms.inserter_upd;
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
                                       size_t node_off, int deep) {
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

static uint32_t __cdecl fa_eol_lab_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.lab_upd, 0xb8, 0); }
static uint32_t __cdecl fa_eol_lab_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.lab_upd, 0xb8, 1); }
static uint32_t __cdecl fa_eol_asteroid_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.asteroid_upd, 0xb8, 0); }
static uint32_t __cdecl fa_eol_asteroid_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.asteroid_upd, 0xb8, 1); }
static uint32_t __cdecl fa_eol_projectile_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.projectile_upd, 0x88, 0); }
static uint32_t __cdecl fa_eol_projectile_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.projectile_upd, 0x88, 1); }
static uint32_t __cdecl fa_eol_acoll_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.acoll_upd, 0xb8, 0); }
static uint32_t __cdecl fa_eol_acoll_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.acoll_upd, 0xb8, 1); }
static uint32_t __cdecl fa_eol_radar_d2(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.radar_upd, 0xb8, 0); }
static uint32_t __cdecl fa_eol_radar_d3(void *s, void **it) { return eol_simple_impl(s, it, (eol_ent_upd_fn)fa_eol_syms.radar_upd, 0xb8, 1); }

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
    void *fns_d2[EOL_NUM_BRIDGES] = {
        (void *)(uintptr_t)fa_eol_inserter_d2,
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
    if (fa_seal_code(page, 4096) && fa_apply_patches(patches, count)) {
        eol_opt_count = count;
        return;
    }
fail:
    VirtualFree(page, 0, MEM_RELEASE);
}
