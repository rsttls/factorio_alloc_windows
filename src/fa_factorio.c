// ============================================================================
// ControlBehaviorManager::update Discovery & Decoder (FA_CB_OPT)
// ============================================================================
// ControlBehaviorManager::update is found through the type information of the program
// and decoded. Its vtable entry then leads to one of the workers in fa_cb.c, the code of the
// program is not changed. Works without a PDB for Factorio 2.0, 2.1 and later versions
// that keep the shape of the function.

FA_INLINE uint32_t fa_read_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

FA_INLINE uint64_t fa_read_u64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

// Next aligned place in the initialized data of the program that holds the value
static const uint8_t *exe_find_value(uintptr_t from, uint64_t value, uint32_t size) {
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)exe_base;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(exe_base + (uint32_t)dos->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        DWORD ch = sec[i].Characteristics;
        if (!(ch & IMAGE_SCN_CNT_INITIALIZED_DATA) || !(ch & IMAGE_SCN_MEM_READ) ||
            (ch & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_DISCARDABLE))) {
            continue;
        }
        uintptr_t n = sec[i].SizeOfRawData;
        if (sec[i].Misc.VirtualSize && n > sec[i].Misc.VirtualSize) n = sec[i].Misc.VirtualSize;
        if (sec[i].VirtualAddress >= exe_image_size || n > exe_image_size - sec[i].VirtualAddress) continue;
        uintptr_t p   = exe_base + sec[i].VirtualAddress;
        uintptr_t end = p + n;
        if (from > p) p = from;
        p = (p + size - 1U) & ~(uintptr_t)(size - 1U);
        if (size == 8U) {
            for (; p + 8U <= end; p += 8U) {
                if (fa_read_u64((const uint8_t *)p) == value) return (const uint8_t *)p;
            }
        } else {
            for (; p + 4U <= end; p += 4U) {
                if (fa_read_u32((const uint8_t *)p) == (uint32_t)value) return (const uint8_t *)p;
            }
        }
    }
    return NULL;
}

// Complete object locator, the RTTI record in front of a vtable
#define RTTI_LOCATOR_BYTES 24U
FA_INLINE int exe_is_locator(uintptr_t loc) {
    uintptr_t rva = loc - exe_base;
    if (rva >= exe_image_size || exe_image_size - rva < RTTI_LOCATOR_BYTES || (rva & 3U) != 0) return 0;
    const uint8_t *p = (const uint8_t *)loc;
    return fa_read_u32(p) == 1U && fa_read_u32(p + 20) == (uint32_t)rva;
}

typedef struct {
    uintptr_t vt;
    uint32_t  offset; // where the base class with this vtable starts in the object
} ExeVtable;

// Collects the vtables of a class, `name` is the decorated name in its type descriptor
static int exe_class_vtables(const char *name, ExeVtable *out, int cap) {
    int n = 0;
    size_t len = strlen(name) + 1U;
    uint64_t head = fa_read_u64((const uint8_t *)name);
    for (const uint8_t *s = exe_find_value(0, head, 8); s; s = exe_find_value((uintptr_t)s + 8U, head, 8)) {
        uintptr_t rva = (uintptr_t)s - exe_base;
        if (exe_image_size - rva < len || memcmp(s, name, len) != 0) continue;
        uint32_t td = (uint32_t)rva - 16U;
        for (const uint8_t *q = exe_find_value(0, td, 4); q; q = exe_find_value((uintptr_t)q + 4U, td, 4)) {
            uintptr_t loc = (uintptr_t)q - 12U;
            if (!exe_is_locator(loc)) continue;
            for (const uint8_t *v = exe_find_value(0, loc, 8); v; v = exe_find_value((uintptr_t)v + 8U, loc, 8)) {
                if (n == cap) return n;
                out[n].vt     = (uintptr_t)v + 8U;
                out[n].offset = fa_read_u32((const uint8_t *)loc + 4);
                n++;
            }
        }
    }
    return n;
}

// ---------------------------------------------------------------------------
// Decoder of the update function
// ---------------------------------------------------------------------------
// Follows every path and knows what each register holds. The function may only read the
// known fields, claim items, update them and finish, everything else is refused. So a
// version that does more work or passes one more argument keeps its own function.

typedef struct {
    uint32_t len;
    uint32_t op;     // two byte opcodes carry 0x0F00
    int      wide;   // 64 bit operand
    int      lock;
    int      reg;
    int      rm;     // -1 when the operand is in memory
    int      base;
    int      index;  // -1 when there is none
    int      scale;
    int32_t  disp;
    int32_t  imm;    // also the distance of a jump
} CbInsn;

typedef enum {
    CBV_CALLER = 0,  // value of the caller or of a function that was called
    CBV_MIXED,       // differs between the paths
    CBV_MANAGER,
    CBV_WORKER,      // worker index as it was passed, the upper half is undefined
    CBV_WORKER64,
    CBV_CONST,       // a = value
    CBV_FIELD,       // a = offset in the manager
    CBV_SCALED,      // worker index times a
    CBV_OUT,         // output of this worker
    CBV_BYTES,       // size of the array that starts at field a
    CBV_COUNT,       // number of items in it
    CBV_CLAIM,       // claimed index plus a
    CBV_STEP,        // counter that started at the claimed index
    CBV_ITEM,        // a = place of the instruction that loaded it
    CBV_VTABLE       // vtable of the item with the same a
} CbKind;

typedef struct {
    int32_t kind;
    int32_t a;
} CbValue;

typedef struct {
    CbValue r[16];
    int32_t depth;   // bytes on the stack since the entry
    int32_t open;    // items are claimed and not finished yet
    int16_t seen;
    int16_t dirty;
} CbState;

typedef struct {
    int32_t   begin, tick, out, stride, atomic, claim, vt_off;
    int       compared;
    uintptr_t finish;
} CbFacts;

#define CB_MAX_CODE 1024U
#define CB_RCX 1
#define CB_RDX 2
#define CB_RSP 4

static int cb_read_insn(const uint8_t *code, uint32_t left, CbInsn *in) {
    uint8_t b[32];
    memset(b, 0, sizeof(b));
    memcpy(b, code, left < 16U ? left : 16U);
    memset(in, 0, sizeof(*in));
    in->rm = in->base = in->index = -1;

    uint32_t n = 0, rex = 0;
    int padded = 0;
    while (n < 8U && (b[n] == 0x66 || b[n] == 0x2E || b[n] == 0xF0)) {
        if (b[n] == 0xF0) in->lock = 1;
        else padded = 1;
        n++;
    }
    if ((b[n] & 0xF0U) == 0x40U) rex = b[n++];
    in->wide = (int)((rex >> 3) & 1U);
    uint32_t op = b[n++];
    if (op == 0x0FU) op = 0x0F00U | b[n++];
    in->op = op;

    uint32_t modrm = 0, imm = 0;
    switch (op) {
        case 0x90: case 0xC3:
            break;
        case 0xE8: case 0xE9:
            imm = 4;
            break;
        case 0xEB:
            imm = 1;
            break;
        case 0x01: case 0x03: case 0x29: case 0x2B: case 0x39: case 0x3B: case 0x85:
        case 0x89: case 0x8B: case 0x8D: case 0xFF: case 0x0F1F: case 0x0FC1:
            modrm = 1;
            break;
        case 0x6B: case 0x83: case 0xC1:
            modrm = 1;
            imm = 1;
            break;
        case 0x69: case 0x81:
            modrm = 1;
            imm = 4;
            break;
        default:
            if ((op & 0xF0U) == 0x50U) {
                in->rm = (int)((op & 7U) | ((rex & 1U) << 3));
            } else if ((op & 0xF8U) == 0xB8U && op < 0x100U) {
                in->rm = (int)((op & 7U) | ((rex & 1U) << 3));
                imm = 4;
            } else if ((op & 0xF0U) == 0x70U && op < 0x100U) {
                imm = 1;
            } else if ((op & 0xFFF0U) == 0x0F80U) {
                imm = 4;
            } else {
                return 0;
            }
            break;
    }
    if (padded && op != 0x0F1FU && op != 0x90U) return 0;
    if (in->lock && op != 0x0FC1U) return 0;

    if (modrm) {
        uint32_t m = b[n++], mod = m >> 6, lo = m & 7U;
        in->reg = (int)(((m >> 3) & 7U) | ((rex & 4U) << 1));
        if (mod == 3U) {
            in->rm = (int)(lo | ((rex & 1U) << 3));
        } else {
            if (lo == 5U && mod == 0U) return 0;
            if (lo == 4U) {
                uint32_t s = b[n++];
                uint32_t x = ((s >> 3) & 7U) | ((rex & 2U) << 2);
                if (x != 4U) {
                    in->index = (int)x;
                    in->scale = 1 << (s >> 6);
                }
                lo = s & 7U;
                if (lo == 5U && mod == 0U) return 0;
            }
            in->base = (int)(lo | ((rex & 1U) << 3));
            if (mod == 1U) {
                in->disp = (int8_t)b[n++];
            } else if (mod == 2U) {
                in->disp = (int32_t)fa_read_u32(b + n);
                n += 4U;
            }
        }
    }
    if (imm == 1U) {
        in->imm = (int8_t)b[n++];
    } else if (imm == 4U) {
        in->imm = (int32_t)fa_read_u32(b + n);
        n += 4U;
    }
    in->len = n;
    return n <= left && n <= 15U;
}

FA_INLINE CbValue cb_value(CbKind kind, int32_t a) {
    CbValue v;
    v.kind = (int32_t)kind;
    v.a    = a;
    return v;
}

FA_INLINE int cb_is(CbValue v, CbKind kind, int32_t a) {
    return v.kind == (int32_t)kind && v.a == a;
}

// Every place that shows a fact has to show the same one
FA_INLINE int cb_fact(int32_t *fact, int32_t v) {
    if (*fact == -1) *fact = v;
    return *fact == v;
}

FA_INLINE int cb_is_saved_reg(int r) {
    return r == 3 || r == 5 || r == 6 || r == 7 || r >= 12;
}

// The four stack slots that the caller provides, functions save registers there
static int cb_is_home_slot(const CbState *st, const CbInsn *in) {
    int64_t at = (int64_t)in->disp - st->depth;
    return in->base == CB_RSP && in->index < 0 && at >= 8 && at <= 32 && (at & 7) == 0;
}

// Value of the 64 bit operand in a register or in memory
static CbValue cb_operand(const CbState *st, const CbInsn *in, uint32_t at, CbFacts *f) {
    if (in->rm >= 0) return in->rm == CB_RSP ? cb_value(CBV_CALLER, 0) : st->r[in->rm];
    if (in->base == CB_RSP) return cb_value(CBV_CALLER, 0);
    CbValue b = st->r[in->base];
    if (in->index < 0) {
        if (b.kind == CBV_MANAGER && in->disp >= 8 && in->disp < 4096 && (in->disp & 7) == 0) {
            return cb_value(CBV_FIELD, in->disp);
        }
        if (b.kind == CBV_ITEM && in->disp == 0) return cb_value(CBV_VTABLE, b.a);
    } else if (b.kind == CBV_FIELD && in->scale == 8 && in->disp == 0) {
        CbValue x = st->r[in->index];
        if ((x.kind == CBV_STEP || cb_is(x, CBV_CLAIM, 0)) && cb_fact(&f->begin, b.a)) {
            return cb_value(CBV_ITEM, (int32_t)at);
        }
    }
    return cb_value(CBV_CALLER, 0);
}

// Sum of two values, only the address of the output is one
static int cb_add(CbValue x, CbValue y, CbValue *sum, CbFacts *f) {
    if (x.kind == CBV_FIELD) {
        CbValue t = x;
        x = y;
        y = t;
    }
    if (x.kind != CBV_SCALED || y.kind != CBV_FIELD) return 0;
    *sum = cb_value(CBV_OUT, 0);
    return cb_fact(&f->out, y.a) && cb_fact(&f->stride, x.a);
}

static int cb_add_const(CbValue *v, int32_t c) {
    if (c == 1 && (v->kind == CBV_STEP || cb_is(*v, CBV_CLAIM, 0))) {
        *v = cb_value(CBV_STEP, 0);
        return 1;
    }
    if (v->kind != CBV_CLAIM || c < -4096 || c > 4096 || v->a + c < 0 || v->a + c > 4096) return 0;
    v->a += c;
    return 1;
}

static void cb_clobber(CbState *st) {
    for (int i = 0; i < 16; i++) {
        if (i != CB_RSP && !cb_is_saved_reg(i)) st->r[i] = cb_value(CBV_CALLER, 0);
    }
}

// Every claim ends with one call of the finish function. A third or fourth argument would
// be a new version of it.
static int cb_check_finish(CbState *st, uintptr_t target, CbFacts *f) {
    int open = st->open;
    st->open = 0;
    if (f->finish == 0) f->finish = target;
    return open && f->finish == target && st->r[CB_RCX].kind == CBV_OUT && cb_is(st->r[CB_RDX], CBV_CLAIM, 0) &&
           st->r[8].kind == CBV_CALLER && st->r[9].kind == CBV_CALLER;
}

// Arguments of the update of one item
static int cb_check_update(const CbState *st, const CbInsn *in, CbFacts *f) {
    if (!st->open || in->base < 0 || in->index >= 0 || in->base == CB_RSP) return 0;
    CbValue vt = st->r[in->base], item = st->r[CB_RCX], tick = st->r[CB_RDX];
    return vt.kind == CBV_VTABLE && cb_is(item, CBV_ITEM, vt.a) && tick.kind == CBV_FIELD &&
           st->r[8].kind == CBV_OUT && st->r[9].kind == CBV_CALLER &&
           in->disp >= 0 && in->disp < 512 && (in->disp & 7) == 0 &&
           cb_fact(&f->tick, tick.a) && cb_fact(&f->vt_off, in->disp);
}

// Number of items, start and end of the claimed range, and the counter in between
FA_INLINE int cb_is_number(CbValue v, const CbFacts *f) {
    return v.kind == CBV_COUNT || v.kind == CBV_STEP || (v.kind == CBV_CLAIM && (v.a == 0 || v.a == f->claim));
}

// Runs one instruction on the state. Returns 0 to refuse, 1 to go on, 2 for a jump that
// may be taken, 3 for one that always is and 4 at the end of the function.
static int cb_step(CbState *st, const CbInsn *in, uintptr_t code, uint32_t len, uint32_t at, CbFacts *f) {
    uint32_t op = in->op;
    int stack = (in->rm == CB_RSP);
    if (op == 0x90U || op == 0x0F1FU) return 1;
    if ((op & 0xF8U) == 0x50U && op < 0x100U) { // push
        if (!cb_is_saved_reg(in->rm) || st->r[in->rm].kind != CBV_CALLER) return 0;
        st->depth += 8;
        return st->depth <= 4096;
    }
    if ((op & 0xF8U) == 0x58U && op < 0x100U) { // pop
        if (!cb_is_saved_reg(in->rm) || st->depth < 8) return 0;
        st->depth -= 8;
        st->r[in->rm] = cb_value(CBV_CALLER, 0);
        return 1;
    }
    if ((op & 0xF0U) == 0x70U || (op & 0xFFF0U) == 0x0F80U) { // conditions of unsigned numbers
        return ((op & 15U) >= 2U && (op & 15U) <= 7U) ? 2 : 0;
    }
    if (op == 0xEBU) return 3;
    if (op == 0xE8U || op == 0xE9U) {
        uintptr_t target = code + at + in->len + (uintptr_t)(intptr_t)in->imm;
        if (op == 0xE9U && target - code < len) return 3;
        if (target - code < len || !cb_check_finish(st, target, f)) return 0;
        if (op == 0xE9U) return st->depth == 0 ? 4 : 0;
        cb_clobber(st);
        return 1;
    }
    if (op == 0xC3U) return (st->depth == 0 && !st->open) ? 4 : 0;
    if (op == 0xFFU) {
        if (in->reg == 2) { // call through memory
            if (in->rm >= 0 || !cb_check_update(st, in, f)) return 0;
            cb_clobber(st);
            return 1;
        }
        return in->reg == 0 && in->wide && in->rm >= 0 && !stack && cb_add_const(&st->r[in->rm], 1); // inc
    }
    if ((op & 0xF8U) == 0xB8U) { // mov constant
        if (in->wide || stack || in->imm < 0) return 0;
        st->r[in->rm] = cb_value(CBV_CONST, in->imm);
        return 1;
    }
    if (op == 0x8BU || op == 0x89U) { // mov
        int dst = (op == 0x8BU) ? in->reg : in->rm;
        int src = (op == 0x8BU) ? in->rm : in->reg;
        if (in->rm < 0 && in->base == CB_RSP) { // save or restore of a register
            if (!in->wide || !cb_is_home_slot(st, in) || !cb_is_saved_reg(in->reg)) return 0;
            if (op == 0x89U) return st->r[in->reg].kind == CBV_CALLER;
            st->r[in->reg] = cb_value(CBV_CALLER, 0);
            return 1;
        }
        if (dst < 0 || dst == CB_RSP || src == CB_RSP) return 0;
        if (!in->wide) {
            if (src < 0 || st->r[src].kind != CBV_WORKER) return 0;
            st->r[dst] = cb_value(CBV_WORKER64, 0);
            return 1;
        }
        CbValue v = (src >= 0) ? st->r[src] : cb_operand(st, in, at, f);
        st->r[dst] = v;
        return v.kind != CBV_CALLER && v.kind != CBV_MIXED;
    }
    if (op == 0x0FC1U) { // xadd
        if (!in->lock || !in->wide || in->rm >= 0 || in->index >= 0 || in->reg == CB_RSP || in->base == CB_RSP) return 0;
        if (st->r[in->base].kind != CBV_MANAGER || in->disp < 8 || in->disp > 4096 || (in->disp & 7) != 0) return 0;
        CbValue n = st->r[in->reg];
        if (n.kind != CBV_CONST || n.a < 1 || n.a > 1024 || st->open) return 0;
        st->r[in->reg] = cb_value(CBV_CLAIM, 0);
        st->open = 1;
        return cb_fact(&f->atomic, in->disp) && cb_fact(&f->claim, n.a);
    }
    if (!in->wide) return 0;
    if (op == 0x8DU) { // lea
        if (in->rm >= 0 || in->reg == CB_RSP || in->base == CB_RSP) return 0;
        CbValue v = st->r[in->base];
        if (in->index >= 0) {
            if (in->scale != 1 || in->disp != 0 || !cb_add(v, st->r[in->index], &v, f)) return 0;
        } else if (!cb_add_const(&v, in->disp)) {
            return 0;
        }
        st->r[in->reg] = v;
        return 1;
    }
    if (op == 0x01U || op == 0x03U || op == 0x29U || op == 0x2BU) { // add and sub
        int into_rm = (op == 0x01U || op == 0x29U);
        int dst = into_rm ? in->rm : in->reg;
        if (dst < 0 || dst == CB_RSP) return 0;
        CbValue y = into_rm ? st->r[in->reg] : cb_operand(st, in, at, f);
        if (op <= 0x03U) return cb_add(st->r[dst], y, &st->r[dst], f);
        CbValue x = st->r[dst];
        if (x.kind != CBV_FIELD || y.kind != CBV_FIELD || x.a != y.a + 8) return 0;
        st->r[dst] = cb_value(CBV_BYTES, y.a);
        return 1;
    }
    if (op == 0x83U || op == 0x81U) { // add and sub of a constant
        if (in->rm < 0 || (in->reg != 0 && in->reg != 5)) return 0;
        if (in->imm < -4096 || in->imm > 4096) return 0;
        int32_t c = (in->reg == 0) ? in->imm : -in->imm;
        if (!stack) return cb_add_const(&st->r[in->rm], c);
        st->depth -= c;
        return (c & 7) == 0 && st->depth >= 0 && st->depth <= 4096;
    }
    if (op == 0x69U || op == 0x6BU) { // imul
        if (in->rm < 0 || stack || in->reg == CB_RSP || in->imm < 8 || in->imm > 4096 || (in->imm & 7) != 0) return 0;
        if (st->r[in->rm].kind != CBV_WORKER64) return 0;
        st->r[in->reg] = cb_value(CBV_SCALED, in->imm);
        return 1;
    }
    if (op == 0xC1U) { // shifts
        if (in->rm < 0 || stack) return 0;
        CbValue *v = &st->r[in->rm];
        if ((in->reg == 7 || in->reg == 5) && in->imm == 3 && v->kind == CBV_BYTES) {
            v->kind = CBV_COUNT;
            return 1;
        }
        if (in->reg != 4 || in->imm < 3 || in->imm > 12 || v->kind != CBV_WORKER64) return 0;
        *v = cb_value(CBV_SCALED, 1 << in->imm);
        return 1;
    }
    if (op == 0x39U || op == 0x3BU || op == 0x85U) { // cmp and test
        if (in->rm < 0 || stack || in->reg == CB_RSP) return 0;
        CbValue x = st->r[in->rm], y = st->r[in->reg];
        if (!cb_is_number(x, f) || !cb_is_number(y, f)) return 0;
        if ((x.kind == CBV_COUNT) != (y.kind == CBV_COUNT)) f->compared = 1;
        return (x.kind != CBV_COUNT || cb_fact(&f->begin, x.a)) && (y.kind != CBV_COUNT || cb_fact(&f->begin, y.a));
    }
    return 0;
}

// Joins the state of a path into the state at `to`. Returns 0 if they do not fit.
static int cb_merge(CbState *to, const CbState *from) {
    if (!to->seen) {
        *to = *from;
        to->seen  = 1;
        to->dirty = 1;
        return 1;
    }
    for (int i = 0; i < 16; i++) {
        CbValue x = to->r[i], y = from->r[i];
        if (x.kind == y.kind && x.a == y.a) continue;
        int counter = (x.kind == CBV_STEP || cb_is(x, CBV_CLAIM, 0)) && (y.kind == CBV_STEP || cb_is(y, CBV_CLAIM, 0));
        CbValue v = cb_value(counter ? CBV_STEP : CBV_MIXED, 0);
        if (v.kind == x.kind) continue;
        to->r[i]  = v;
        to->dirty = 1;
    }
    return to->depth == from->depth && to->open == from->open;
}

static int cb_decode_update(uintptr_t code, uint32_t len, FaCbmInfo *out) {
    if (len == 0 || len > CB_MAX_CODE) return 0;
    size_t bytes = (size_t)len * sizeof(CbState);
    CbState *st = (CbState *)VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!st) return 0;
    CbFacts f = { -1, -1, -1, -1, -1, -1, -1, 0, 0 };
    st[0].seen = st[0].dirty = 1;
    st[0].r[CB_RCX] = cb_value(CBV_MANAGER, 0);
    st[0].r[CB_RDX] = cb_value(CBV_WORKER, 0);

    int ok = 1, again = 1;
    while (ok && again) {
        again = 0;
        for (uint32_t at = 0; ok && at < len; at++) {
            if (!st[at].dirty) continue;
            st[at].dirty = 0;
            CbState cur = st[at];
            CbInsn in;
            ok = cb_read_insn((const uint8_t *)code + at, len - at, &in);
            int flow = ok ? cb_step(&cur, &in, code, len, at, &f) : 0;
            uint32_t next = at + in.len;
            uint32_t jump = next + (uint32_t)in.imm;
            if (flow == 0) ok = 0;
            if (flow == 1 || flow == 2) ok = ok && next < len && cb_merge(&st[next], &cur);
            if (flow == 2 || flow == 3) {
                ok = ok && jump < len && cb_merge(&st[jump], &cur);
                if (ok && jump <= at && st[jump].dirty) again = 1;
            }
        }
    }
    VirtualFree(st, 0, MEM_RELEASE);
    if (!ok || !f.compared || f.finish == 0 || f.vt_off < 0 || exe_function_size(f.finish) == 0) return 0;
    const int32_t field[5] = { f.begin, f.begin + 8, f.tick, f.out, f.atomic };
    for (int i = 0; i < 5; i++) {
        if (field[i] < 8) return 0;
        for (int j = 0; j < i; j++) {
            if (field[i] == field[j]) return 0;
        }
    }
    memset(out, 0, sizeof(*out));
    out->finish_addr = f.finish;
    out->begin_off   = (uint32_t)f.begin;
    out->end_off     = (uint32_t)f.begin + 8U;
    out->tick_off    = (uint32_t)f.tick;
    out->mt_out_off  = (uint32_t)f.out;
    out->mt_stride   = (uint32_t)f.stride;
    out->atomic_off  = (uint32_t)f.atomic;
    out->vt_idx      = (uint32_t)f.vt_off >> 3;
    out->valid       = 1;
    return 1;
}

// GenericOnOffControlBehavior::computeOnOffState loads and tests both wires the same way,
// and stores the state byte in front of its change flag. The offsets are hints only.
static int cb_decode_wires(const uint8_t *c, uint32_t len, uint32_t limit, FaCbmInfo *out) {
    uint32_t wire[2] = { 0, 0 }, state = 0;
    uint8_t  field = 0;
    int      n = 0;
    for (uint32_t i = 0; i + 16U <= len; i++) {
        if (c[i] == 0x48 && c[i + 1] == 0x8b && c[i + 2] == 0x81 && c[i + 7] == 0x48 && c[i + 8] == 0x85 &&
            c[i + 9] == 0xc0 && c[i + 10] == 0x74 && c[i + 12] == 0x80 && c[i + 13] == 0x78 && c[i + 15] == 0) {
            if (n == 2 || (n == 1 && c[i + 14] != field)) return 0;
            wire[n++] = fa_read_u32(c + i + 3);
            field = c[i + 14];
        }
        if (c[i] == 0x88 && c[i + 1] == 0x83 && c[i + 6] == 0xc6 && c[i + 7] == 0x83 && c[i + 12] == 0 &&
            fa_read_u32(c + i + 8) == fa_read_u32(c + i + 2) + 1U) {
            state = fa_read_u32(c + i + 2);
        }
    }
    if (n != 2 || wire[0] == wire[1] || ((wire[0] | wire[1]) & 7U) != 0) return 0;
    if (wire[0] < 8U || wire[1] < 8U || wire[0] >= limit || wire[1] >= limit) return 0;
    out->goocb_red_off   = wire[0];
    out->goocb_grn_off   = wire[1];
    out->goocb_state_off = (state < limit) ? state : 0;
    out->goocb_valid     = 1;
    return 1;
}

// Every inserter update starts with the common on and off logic, its calls lead there
static void discover_goocb(FaCbmInfo *out) {
    ExeVtable vt[8];
    int n = exe_class_vtables(".?AVInserterControlBehavior@@", vt, 8);
    for (int i = 0; i < n; i++) {
        uintptr_t fn = ((const uintptr_t *)vt[i].vt)[out->vt_idx];
        uint32_t len = pc_in_exe_text(fn) ? exe_function_size(fn) : 0;
        if (vt[i].offset < 64U || vt[i].offset > 4096U) continue;
        for (uint32_t at = 0; at + 5U <= len; at++) {
            const uint8_t *p = (const uint8_t *)fn + at;
            if (p[0] != 0xe8) continue;
            uintptr_t target = (uintptr_t)p + 5U + (uintptr_t)(intptr_t)(int32_t)fa_read_u32(p + 1);
            uint32_t tlen = pc_in_exe_text(target) ? exe_function_size(target) : 0;
            if (tlen && cb_decode_wires((const uint8_t *)target, tlen, vt[i].offset, out)) {
                out->goocb_delta = -(int32_t)vt[i].offset;
                return;
            }
        }
    }
}

static void discover_cbm(FaCbmInfo *out) {
    ExeVtable vt[8];
    int found = 0;
    memset(out, 0, sizeof(*out));
    int n = exe_class_vtables(".?AVControlBehaviorManager@@", vt, 8);
    for (int i = 0; i < n; i++) {
        uintptr_t *slot = (uintptr_t *)vt[i].vt;
        for (int k = 0; k < 16 && pc_in_exe_text(slot[k]); k++) {
            FaCbmInfo c;
            if (!cb_decode_update(slot[k], exe_function_size(slot[k]), &c)) continue;
            c.slot = &slot[k];
            *out = c;
            found++;
        }
    }
    if (found != 1) memset(out, 0, sizeof(*out));
    else discover_goocb(out);
}
