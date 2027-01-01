// ============================================================================
// ControlBehaviorManager::update Discovery & Decoder (FA_CB_OPT)
// ============================================================================
// Find ControlBehaviorManager::update using RTTI and validate the native worker
// before redirecting its vtable entry to fa_cb.c. No PDB is required. This
// branch targets the Factorio 2.1.28 win64 executable.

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
    if (!exe_base) return 0;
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

// Before the original is replaced it runs in this interpreter with made up lists. It has
// to make the same calls as the replacement and do nothing else, otherwise a game update
// could change its work without a notice. The top byte of a made up address is its kind.
enum { CBM_MANAGER = 1, CBM_LIST, CBM_BEHAVIOR, CBM_VTABLE, CBM_METHOD, CBM_OUTPUT, CBM_STACK };
#define CBM_PTR(kind) (((uint64_t)(kind) << 56) + 0x5a5a5000U)
#define CBM_APART     4096U // distance of two behaviors
#define CBM_SLOTS     64U
// Leave 32 bytes of Win64 shadow space (home slots [rsp+8..rsp+32]) inside stack[]
#define CBM_TOP       (CBM_PTR(CBM_STACK) + (CBM_SLOTS - 5U) * 8U)

enum { CBM_REFUSE, CBM_NEXT, CBM_RETURN };
enum { CBM_REACHED = 1, CBM_TAKEN = 2, CBM_PASSED = 4 };
enum { CBM_ADD = 0, CBM_SUB = 5, CBM_CMP = 7, CBM_TEST }; // x86 numbers, except for test
#define CB_RAX 0
#define CB_R8  8
#define CB_R9  9

typedef struct {
    uint64_t v;
    int      known; // 0 for what the caller or a call left behind
} CbmValue;

typedef struct {
    const uint8_t   *code;
    uint32_t         len, pos;
    uintptr_t        addr;
    const FaCbmInfo *cbm;
    uint8_t         *seen;            // what the runs did at each instruction
    CbmValue         reg[16], stack[CBM_SLOTS], mem;
    int              flags, zf, cf;   // flags is 0 for none, 1 for only zf, 2 for both
    uint64_t         tick, output, count, next;
    uint64_t         others;          // what other workers claim after each batch
    uint64_t         start, cur, end; // the claimed batch
    int              batches, open;   // an open batch waits for finish
    int              looping, stored; // after an update, after a change of the stack
    int              result;          // rax holds something that nothing used
} CbmRun;

FA_INLINE int cbm_is(const CbmRun *r, int reg, uint64_t v) {
    return r->reg[reg].known && r->reg[reg].v == v;
}

FA_INLINE int cbm_is_cond(const CbInsn *in) {
    if ((in->op & 0xF0U) == 0x70U && in->op < 0x100U) return (int)(in->op & 15U);
    if ((in->op & 0xFFF0U) == 0x0F80U) return (int)(in->op & 15U);
    return -1;
}

static int cbm_address(const CbmRun *r, const CbInsn *in, uint64_t *addr) {
    if (in->base < 0 || !r->reg[in->base].known) return 0;
    *addr = r->reg[in->base].v + (uint64_t)(int64_t)in->disp;
    if (in->index < 0) return 1;
    *addr += r->reg[in->index].v * (uint64_t)in->scale;
    return r->reg[in->index].known;
}

// Only the stack can be written, NULL for memory that the original should not touch
static CbmValue *cbm_memory(CbmRun *r, uint64_t addr) {
    const FaCbmInfo *c = r->cbm;
    const uint64_t off = addr - CBM_PTR(addr >> 56);
    r->mem.v = 0;
    r->mem.known = 1;
    switch (addr >> 56) {
    case CBM_STACK:
        return (addr >= r->reg[CB_RSP].v && off < CBM_SLOTS * 8U && !(off & 7U)) ? &r->stack[off / 8U] : NULL;
    case CBM_MANAGER:
        if (off == c->atomic_off)      break;
        else if (off == c->begin_off)  r->mem.v = CBM_PTR(CBM_LIST);
        else if (off == c->end_off)    r->mem.v = CBM_PTR(CBM_LIST) + r->count * 8U;
        else if (off == c->tick_off)   r->mem.v = r->tick;
        else if (off == c->mt_out_off) r->mem.v = CBM_PTR(CBM_OUTPUT);
        break;
    case CBM_LIST:
        if (off / 8U < r->count && !(off & 7U)) r->mem.v = CBM_PTR(CBM_BEHAVIOR) + off / 8U * CBM_APART;
        break;
    case CBM_BEHAVIOR:
        if (off == r->cur * CBM_APART) r->mem.v = CBM_PTR(CBM_VTABLE);
        break;
    case CBM_VTABLE:
        if (off == c->vt_idx * 8U) r->mem.v = CBM_PTR(CBM_METHOD);
        break;
    }
    return r->mem.v ? &r->mem : NULL;
}

FA_INLINE int cbm_is_stack(const CbmRun *r, const CbmValue *p) {
    return p >= r->stack && p < r->stack + CBM_SLOTS;
}

static int cbm_set(CbmRun *r, CbmValue *dst, uint64_t v) {
    if (!dst || dst == &r->mem) return CBM_REFUSE;
    if (cbm_is_stack(r, dst)) r->stored = 1;
    if (dst == &r->reg[CB_RAX]) r->result = 1;
    dst->v = v;
    dst->known = 1;
    return CBM_NEXT;
}

static int cbm_alu(CbmRun *r, uint32_t op, CbmValue *dst, const CbmValue *src) {
    const uint64_t a = dst->v, b = src->v;
    const uint64_t v = (op == CBM_ADD) ? (a + b) : (op == CBM_TEST) ? (a & b) : (a - b);
    if (!dst->known || !src->known || (op != CBM_ADD && op < CBM_SUB) || op == 6) return CBM_REFUSE;
    r->flags = 2;
    r->zf = (v == 0);
    r->cf = (op == CBM_ADD) ? (v < a) : (op != CBM_TEST && a < b);
    if (op == CBM_ADD || op == CBM_SUB) return cbm_set(r, dst, v);
    if (dst == &r->reg[CB_RAX] || src == &r->reg[CB_RAX]) r->result = 0;
    return CBM_NEXT;
}

static int cbm_end_call(CbmRun *r) {
    for (int i = 0; i < 16; i++) {
        if (i != CB_RSP && !cb_is_saved_reg(i)) r->reg[i].known = 0;
    }
    r->flags = r->stored = r->result = 0;
    return CBM_NEXT;
}

static int cbm_visit(CbmRun *r) {
    if (!r->open || r->cur >= r->end || !cbm_is(r, CB_RCX, CBM_PTR(CBM_BEHAVIOR) + r->cur * CBM_APART) ||
        !cbm_is(r, CB_RDX, r->tick) || !cbm_is(r, CB_R8, r->output)) return CBM_REFUSE;
    // Between two updates only one more argument sets R9 or writes the stack
    if (r->looping && (r->stored || r->reg[CB_R9].known)) return CBM_REFUSE;
    r->cur++;
    r->looping = 1;
    return cbm_end_call(r);
}

static int cbm_finish(CbmRun *r) {
    if (!r->open || r->cur != r->end || !cbm_is(r, CB_RCX, r->output) || !cbm_is(r, CB_RDX, r->start) ||
        r->reg[CB_R8].known || r->reg[CB_R9].known) return CBM_REFUSE;
    r->open = 0;
    return cbm_end_call(r);
}

static int cbm_claim(CbmRun *r, CbmValue *step) {
    if (r->open || !step->known || step->v == 0 || step->v > 1024U) return CBM_REFUSE;
    r->start = r->cur = r->end = r->next;
    if (r->start < r->count) r->end += (r->count - r->start < step->v) ? (r->count - r->start) : step->v;
    r->next += step->v + r->others;
    r->batches++;
    r->open = 1;
    r->flags = r->looping = 0;
    return cbm_set(r, step, r->start);
}

static int cbm_jump(CbmRun *r, int64_t rel) {
    const uint64_t target = (uint64_t)r->pos + (uint64_t)rel;
    if (target < r->len) {
        r->pos = (uint32_t)target;
        return CBM_NEXT;
    }
    if (r->addr + target != r->cbm->finish_addr || !cbm_finish(r)) return CBM_REFUSE;
    return (r->reg[CB_RSP].v == CBM_TOP) ? CBM_RETURN : CBM_REFUSE;
}

static int cbm_step(CbmRun *r) {
    const uint32_t at = r->pos;
    CbInsn in;
    if (!cb_read_insn(r->code + at, r->len - at, &in)) return CBM_REFUSE;
    r->seen[at] |= CBM_REACHED;
    r->pos += in.len;

    const uint32_t op = in.op;
    if (op == 0x90U || op == 0x0F1FU) return CBM_NEXT;

    const int cc = cbm_is_cond(&in);
    if (cc >= 0) {
        if (cc < 2 || cc > 7 || r->flags < ((cc & 2) ? 2 : 1)) return CBM_REFUSE;
        const int taken = ((((cc & 4) && r->zf) || ((cc & 2) && r->cf)) != (cc & 1));
        r->seen[at] |= taken ? CBM_TAKEN : CBM_PASSED;
        return taken ? cbm_jump(r, in.imm) : CBM_NEXT;
    }
    if (op == 0xEBU || op == 0xE9U) return cbm_jump(r, in.imm);
    if (op == 0xE8U) {
        return (r->addr + r->pos + (uint64_t)(int64_t)in.imm == r->cbm->finish_addr) ? cbm_finish(r) : CBM_REFUSE;
    }
    if (op == 0xC3U) {
        return (r->reg[CB_RSP].v == CBM_TOP && !r->result) ? CBM_RETURN : CBM_REFUSE;
    }
    if ((op & 0xF8U) == 0x50U && op < 0x100U) { // push
        if (in.rm == CB_RSP) return CBM_REFUSE;
        r->reg[CB_RSP].v -= 8U;
        CbmValue *slot = cbm_memory(r, r->reg[CB_RSP].v);
        if (!slot) return CBM_REFUSE;
        r->stored = 1;
        *slot = r->reg[in.rm];
        return CBM_NEXT;
    }
    if ((op & 0xF8U) == 0x58U && op < 0x100U) { // pop
        if (in.rm == CB_RSP) return CBM_REFUSE;
        CbmValue *slot = cbm_memory(r, r->reg[CB_RSP].v);
        if (!slot) return CBM_REFUSE;
        r->reg[CB_RSP].v += 8U;
        r->reg[in.rm] = *slot;
        return CBM_NEXT;
    }
    if ((op & 0xF8U) == 0xB8U && op < 0x100U) { // mov r32, imm32
        if (in.wide || in.rm == CB_RSP) return CBM_REFUSE;
        return cbm_set(r, &r->reg[in.rm], (uint64_t)(uint32_t)in.imm);
    }

    CbmValue imm;
    imm.v = (uint64_t)(int64_t)in.imm;
    imm.known = 1;
    CbmValue one;
    one.v = 1;
    one.known = 1;

    CbmValue *reg = &r->reg[in.reg];
    CbmValue *rm = NULL;
    uint64_t addr = 0;
    if (in.rm >= 0) {
        rm = &r->reg[in.rm];
    } else if (op == 0x8DU) {
        if (!in.wide || !cbm_address(r, &in, &addr)) return CBM_REFUSE;
        return cbm_set(r, reg, addr);
    } else {
        if (!cbm_address(r, &in, &addr)) return CBM_REFUSE;
        rm = cbm_memory(r, addr);
    }
    const uint32_t ext = (uint32_t)in.reg & 7U;
    if (op == 0x0FC1U) {
        if (!in.lock || !in.wide || in.rm >= 0) return CBM_REFUSE;
        return (addr == CBM_PTR(CBM_MANAGER) + r->cbm->atomic_off) ? cbm_claim(r, reg) : CBM_REFUSE;
    }
    if (!rm) return CBM_REFUSE;
    if (op == 0xFFU && ext == 2U) {
        return (rm->known && rm->v == CBM_PTR(CBM_METHOD)) ? cbm_visit(r) : CBM_REFUSE;
    }
    if (!in.wide) {
        if (op == 0x89U && in.rm >= 0 && reg->known) return cbm_set(r, rm, (uint32_t)reg->v);
        if (op == 0x8BU && in.rm >= 0 && rm->known) return cbm_set(r, reg, (uint32_t)rm->v);
        return CBM_REFUSE;
    }
    switch (op) {
    case 0x89U:
        if (cbm_is_stack(r, rm) && !reg->known) {
            r->stored = 1;
            *rm = *reg;
            return CBM_NEXT;
        }
        return reg->known ? cbm_set(r, rm, reg->v) : CBM_REFUSE;
    case 0x8BU:
        if (cbm_is_stack(r, rm) && !rm->known) {
            *reg = *rm;
            return CBM_NEXT;
        }
        return rm->known ? cbm_set(r, reg, rm->v) : CBM_REFUSE;
    case 0x01U:
    case 0x29U:
    case 0x39U:
        return cbm_alu(r, op >> 3, rm, reg);
    case 0x03U:
    case 0x2BU:
    case 0x3BU:
        return cbm_alu(r, op >> 3, reg, rm);
    case 0x81U:
    case 0x83U:
        return cbm_alu(r, ext, rm, &imm);
    case 0x85U:
        return cbm_alu(r, CBM_TEST, rm, reg);
    case 0xFFU: // inc keeps the carry flag
        if (ext != 0U || !cbm_alu(r, CBM_ADD, rm, &one)) return CBM_REFUSE;
        r->flags = 1;
        return CBM_NEXT;
    case 0x69U:
    case 0x6BU:
        r->flags = 0;
        return rm->known ? cbm_set(r, reg, rm->v * imm.v) : CBM_REFUSE;
    case 0xC1U:
        r->flags = 0;
        if (!rm->known) return CBM_REFUSE;
        if (ext == 4U) return cbm_set(r, rm, rm->v << (imm.v & 63U));
        if (ext == 5U) return cbm_set(r, rm, rm->v >> (imm.v & 63U));
        if (ext == 7U) return cbm_set(r, rm, (uint64_t)((int64_t)rm->v >> (imm.v & 63U)));
        return CBM_REFUSE;
    }
    return CBM_REFUSE;
}

// True when the original claims batches until the end of the list, updates their behaviors
// in order, finishes each batch and does nothing else
static int cb_same_work(const uint8_t *code, uint32_t len, uintptr_t base_addr, const FaCbmInfo *cbm) {
    if (len == 0 || len > CB_MAX_CODE) return 0;
    uint8_t seen[CB_MAX_CODE];
    memset(seen, 0, len);
    for (uint32_t i = 0; i < 84U; i++) {
        // Lists of 0 to 39 behaviors, one that needs all 64 bits of an index and one
        // where the end of the first batch overflows
        uint64_t count = i / 2U, next = 0;
        if (count == 40U) { next = 1ULL << 40; count += next; }
        if (count == 41U) next = 0ULL - 4ULL;
        const uint32_t worker = (i & 1U) * 5U;
        CbmRun r;
        memset(&r, 0, sizeof(r));
        r.code   = code;
        r.len    = len;
        r.addr   = base_addr;
        r.cbm    = cbm;
        r.seen   = seen;
        r.tick   = (i & 1U) ? 0xfedcba9876543210ULL : 0x0123456789abcdefULL;
        r.output = CBM_PTR(CBM_OUTPUT) + (uint64_t)worker * cbm->mt_stride;
        r.count  = count;
        r.next   = next;
        r.others = (i & 1U) * 8U;
        r.reg[CB_RCX].v = CBM_PTR(CBM_MANAGER);
        r.reg[CB_RCX].known = 1;
        r.reg[CB_RDX].v = 0x5a5a5a5a00000000ULL | worker;
        r.reg[CB_RDX].known = 1;
        r.reg[CB_RSP].v = CBM_TOP;
        r.reg[CB_RSP].known = 1;

        int state = CBM_NEXT;
        for (int steps = 0; state == CBM_NEXT && steps < 10000; steps++) state = cbm_step(&r);
        if (state != CBM_RETURN || !r.batches || r.open || (r.next < r.count && r.start < r.count)) return 0;
    }
    // An instruction or a condition that no run needed could do anything
    for (uint32_t pos = 0; pos < len;) {
        CbInsn in;
        if (!cb_read_insn(code + pos, len - pos, &in)) return 0;
        const uint8_t all = (cbm_is_cond(&in) >= 0) ? (CBM_REACHED | CBM_TAKEN | CBM_PASSED) : CBM_REACHED;
        if (seen[pos] != all && in.op != 0x90U && in.op != 0x0F1FU) return 0;
        pos += in.len;
    }
    return 1;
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
    if (!cb_same_work((const uint8_t *)code, len, code, out)) {
        memset(out, 0, sizeof(*out));
        return 0;
    }
    out->valid = 1;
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


// ============================================================================
// Full x86-64 Instruction Decoder (shared by EN / EOL / RADAR / RADAR_SCAN)
// ============================================================================
typedef struct {
    uint8_t  len;
    uint8_t  rex;
    uint8_t  has_lock;
    uint8_t  pfx66;
    uint8_t  pfx_rep;   // 0, 0xf2, or 0xf3
    uint8_t  pfx_other; // segment or address size
    uint8_t  op_class;  // 1=1-byte, 2=0x0f, 3=0x0f38, 4=0x0f3a, 5=VEX, 6=EVEX
    uint8_t  op;
    uint8_t  has_modrm;
    uint8_t  mod;
    uint8_t  reg;       // 0..15
    uint8_t  rm;        // 0..15
    uint8_t  has_sib;
    uint8_t  sib_scale; // 1,2,4,8
    uint8_t  sib_index; // 0..15
    uint8_t  sib_base;  // 0..15
    int8_t   mem_base;  // 0..15 or -1 (RIP-rel / disp32-only / scaled index)
    uint8_t  is_rip_rel;
    uint8_t  has_disp;
    uint8_t  has_imm;
    uint8_t  is_branch;
    uint8_t  is_ret;
    int32_t  disp;
    int64_t  imm;
} X86Insn;

static inline int x86_read_i8(const uint8_t *p, size_t max_len, size_t *pos, int8_t *out) {
    if (*pos + 1U > max_len) return 0;
    *out = (int8_t)p[*pos];
    *pos += 1U;
    return 1;
}

static inline int x86_read_i16(const uint8_t *p, size_t max_len, size_t *pos, int16_t *out) {
    if (*pos + 2U > max_len) return 0;
    uint16_t v;
    memcpy(&v, p + *pos, 2);
    *out = (int16_t)v;
    *pos += 2U;
    return 1;
}

static inline int x86_read_i32(const uint8_t *p, size_t max_len, size_t *pos, int32_t *out) {
    if (*pos + 4U > max_len) return 0;
    uint32_t v;
    memcpy(&v, p + *pos, 4);
    *out = (int32_t)v;
    *pos += 4U;
    return 1;
}

static inline int x86_read_i64(const uint8_t *p, size_t max_len, size_t *pos, int64_t *out) {
    if (*pos + 8U > max_len) return 0;
    uint64_t v;
    memcpy(&v, p + *pos, 8);
    *out = (int64_t)v;
    *pos += 8U;
    return 1;
}

static int x86_decode_insn(const uint8_t *code, size_t max_len, X86Insn *out) {
    memset(out, 0, sizeof(*out));
    out->mem_base = -1;
    if (!code || max_len == 0) return 0;

    size_t pos = 0;
    int pfx67 = 0;
    // Legacy prefixes
    while (pos < max_len && pos < 15U) {
        uint8_t b = code[pos];
        if (b == 0xf0) { out->has_lock = 1; pos++; }
        else if (b == 0xf2 || b == 0xf3) { out->pfx_rep = b; pos++; }
        else if (b == 0x66) { out->pfx66 = 1; pos++; }
        else if (b == 0x67) { pfx67 = 1; out->pfx_other = 1; pos++; }
        else if (b == 0x26 || b == 0x2e || b == 0x36 || b == 0x3e || b == 0x64 || b == 0x65) { out->pfx_other = 1; pos++; }
        else break;
    }
    if (pos >= max_len) return 0;

    uint8_t b = code[pos];
    uint8_t vex_map = 0;
    // VEX prefixes (2-byte 0xc5, 3-byte 0xc4)
    if (b == 0xc4 || b == 0xc5) {
        out->op_class = 5;
        if (b == 0xc5) {
            if (pos + 3U > max_len) return 0;
            uint8_t vex1 = code[pos + 1U];
            vex_map = 1U;
            out->rex = (uint8_t)((~vex1 >> 5) & 4U);
            pos += 2U;
            out->op = code[pos++];
        } else {
            if (pos + 4U > max_len) return 0;
            uint8_t vex1 = code[pos + 1U];
            uint8_t vex2 = code[pos + 2U];
            vex_map = (uint8_t)(vex1 & 0x1fU);
            if (vex_map < 1U || vex_map > 3U) return 0;
            out->rex = (uint8_t)(((~vex1 >> 5) & 7U) | ((vex2 & 0x80U) ? 8U : 0U));
            pos += 3U;
            out->op = code[pos++];
        }
        if (vex_map == 1U && out->op == 0x77U) {
            // vzeroupper / vzeroall have no ModRM
            out->len = (uint8_t)pos;
            return (pos <= 15U);
        }
        out->has_modrm = 1;
        goto decode_modrm;
    }
    // EVEX prefix (0x62)
    if (b == 0x62) {
        if (pos + 5U > max_len) return 0;
        uint8_t p0 = code[pos + 1U];
        uint8_t p1 = code[pos + 2U];
        if ((p0 & 0x0cU) != 0U || (p1 & 0x04U) == 0U) return 0;
        vex_map = (uint8_t)(p0 & 0x03U);
        if (vex_map < 1U || vex_map > 3U) return 0;
        out->op_class = 6;
        out->rex = (uint8_t)(((~p0 >> 5) & 7U) | ((p1 & 0x80U) ? 8U : 0U));
        pos += 4U;
        out->op = code[pos++];
        out->has_modrm = 1;
        goto decode_modrm;
    }

    // REX prefix
    if (b >= 0x40 && b <= 0x4f) {
        out->rex = (uint8_t)(b & 0x0fU);
        pos++;
        if (pos >= max_len) return 0;
        b = code[pos];
    }

    // Opcode
    if (b == 0x0f) {
        pos++;
        if (pos >= max_len) return 0;
        uint8_t op2 = code[pos++];
        if (op2 == 0x38 || op2 == 0x3a) {
            if (pos >= max_len) return 0;
            out->op_class = (op2 == 0x3a) ? 4 : 3;
            out->op = code[pos++];
            out->has_modrm = 1;
            goto decode_modrm;
        }
        out->op_class = 2;
        out->op = op2;
        // 0f 80..8f: Jcc rel32
        if (op2 >= 0x80 && op2 <= 0x8f) {
            if (out->pfx66) return 0; // rel16 on AMD, rel32 on Intel
            int32_t rel = 0;
            if (!x86_read_i32(code, max_len, &pos, &rel)) return 0;
            out->is_branch = 1;
            out->has_imm = 1;
            out->imm = rel;
            out->len = (uint8_t)pos;
            return (pos <= 15U);
        }
        // 0f 05 (syscall), 0f 0b (ud2), 0f 31 (rdtsc), 0f a2 (cpuid), 0f 77 (emms), 0f 08/09, 0f c8..cf (bswap)
        if (op2 == 0x05 || op2 == 0x0b || op2 == 0x31 || op2 == 0x77 || op2 == 0xa2 ||
            op2 == 0x08 || op2 == 0x09 || op2 == 0xae || (op2 >= 0xc8 && op2 <= 0xcf) ||
            op2 == 0xa0 || op2 == 0xa1 || op2 == 0xa8 || op2 == 0xa9 || op2 == 0x34 || op2 == 0x35) {
            if (op2 == 0xae) { out->has_modrm = 1; goto decode_modrm; }
            out->len = (uint8_t)pos;
            return (pos <= 15U);
        }
        // Reject privileged opcodes without ModRM, 3DNow, and SSE4a with two immediates
        if (op2 == 0x06 || op2 == 0x07 || op2 == 0x0e || op2 == 0x0f || op2 == 0x30 || op2 == 0x32 ||
            op2 == 0x33 || op2 == 0x37 || op2 == 0xaa || (op2 == 0x78 && (out->pfx66 || out->pfx_rep))) {
            return 0;
        }
        // 0f 1e fa (endbr64) / 0f 1f (multi-byte nop) / 0f 18 (prefetch) / most 0f xx have modrm
        out->has_modrm = 1;
        goto decode_modrm;
    }

    // 1-byte opcode
    out->op_class = 1;
    out->op = b;
    pos++;

    // Classify 1-byte opcodes
    if (b == 0xc3 || b == 0xcb) {
        out->is_ret = 1;
        out->is_branch = 1;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    if (b == 0xc2 || b == 0xca) {
        int16_t imm = 0;
        if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
        out->is_ret = 1;
        out->is_branch = 1;
        out->has_imm = 1;
        out->imm = imm;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    if (b == 0xc8) {
        // enter imm16, imm8
        int16_t imm16 = 0;
        int8_t  imm8  = 0;
        if (!x86_read_i16(code, max_len, &pos, &imm16)) return 0;
        if (!x86_read_i8(code, max_len, &pos, &imm8)) return 0;
        out->has_imm = 1;
        out->imm = (uint16_t)imm16;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    if (b == 0x90 || (b >= 0x91 && b <= 0x97) || b == 0x9b || b == 0xcc || b == 0xc9 ||
        b == 0x98 || b == 0x99 || b == 0x9c || b == 0x9d || b == 0x9e || b == 0x9f ||
        b == 0xf1 || b == 0xf4 || b == 0xf5 || b == 0xf8 || b == 0xf9 || b == 0xfa ||
        b == 0xfb || b == 0xfc || b == 0xfd || (b >= 0x50 && b <= 0x5f) ||
        (b >= 0x6c && b <= 0x6f) || (b >= 0xec && b <= 0xef) ||
        b == 0xa4 || b == 0xa5 || b == 0xa6 || b == 0xa7 ||
        b == 0xaa || b == 0xab || b == 0xac || b == 0xad || b == 0xae || b == 0xaf || b == 0xd7) {
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // Jcc rel8, loop*, jrcxz, jmp rel8
    if ((b >= 0x70 && b <= 0x7f) || (b >= 0xe0 && b <= 0xe3) || b == 0xeb) {
        int8_t rel = 0;
        if (!x86_read_i8(code, max_len, &pos, &rel)) return 0;
        out->is_branch = 1;
        out->has_imm = 1;
        out->imm = rel;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // call rel32 / jmp rel32
    if (b == 0xe8 || b == 0xe9) {
        if (out->pfx66 && !(out->rex & 8U)) return 0;
        int32_t rel = 0;
        if (!x86_read_i32(code, max_len, &pos, &rel)) return 0;
        out->is_branch = 1;
        out->has_imm = 1;
        out->imm = rel;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // mov r8, imm8
    if (b >= 0xb0 && b <= 0xb7) {
        int8_t imm = 0;
        if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
        out->has_imm = 1;
        out->imm = (uint8_t)imm;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // mov r16/32/64, imm16/32/64
    if (b >= 0xb8 && b <= 0xbf) {
        if (out->rex & 8U) {
            int64_t imm = 0;
            if (!x86_read_i64(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        } else if (out->pfx66) {
            int16_t imm = 0;
            if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = (uint16_t)imm;
        } else {
            int32_t imm = 0;
            if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = (uint32_t)imm;
        }
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // ALU AL, imm8 / in/out imm8
    if (b == 0x04 || b == 0x0c || b == 0x14 || b == 0x1c || b == 0x24 || b == 0x2c ||
        b == 0x34 || b == 0x3c || b == 0xa8 || b == 0xcd || b == 0x6a ||
        (b >= 0xe4 && b <= 0xe7)) {
        int8_t imm = 0;
        if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
        out->has_imm = 1;
        out->imm = imm;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // ALU rAX, imm16/32
    if (b == 0x05 || b == 0x0d || b == 0x15 || b == 0x1d || b == 0x25 || b == 0x2d ||
        b == 0x35 || b == 0x3d || b == 0xa9 || b == 0x68) {
        if (out->pfx66 && !(out->rex & 8U)) {
            int16_t imm = 0;
            if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        } else {
            int32_t imm = 0;
            if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        }
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // moffs mov (a0..a3)
    if (b >= 0xa0 && b <= 0xa3) {
        size_t msz = pfx67 ? 4U : 8U;
        if (pos + msz > max_len) return 0;
        pos += msz;
        out->len = (uint8_t)pos;
        return (pos <= 15U);
    }
    // Reject unknown/rare legacy 1-byte opcodes cleanly
    if (b == 0x06 || b == 0x07 || b == 0x0e || b == 0x16 || b == 0x17 || b == 0x1e || b == 0x1f ||
        b == 0x27 || b == 0x2f || b == 0x37 || b == 0x3f || b == 0x60 || b == 0x61 || b == 0x9a ||
        b == 0xea || b == 0xce || b == 0xcf || (b >= 0xd4 && b <= 0xd6)) {
        return 0;
    }
    // A REX only counts right before the opcode, reject one before another prefix
    if ((b & 0xf0) == 0x40 || (b & 0xe7) == 0x26 || (b >= 0x64 && b <= 0x67) || b == 0x62 ||
        b == 0xc4 || b == 0xc5 || b == 0xf0 || b == 0xf2 || b == 0xf3) {
        return 0;
    }

    // All remaining 1-byte opcodes use ModRM
    out->has_modrm = 1;

decode_modrm:
    if (pos >= max_len) return 0;
    uint8_t modrm = code[pos++];
    uint8_t mod = (uint8_t)(modrm >> 6);
    uint8_t reg_raw = (uint8_t)((modrm >> 3) & 7U);
    uint8_t rm_raw  = (uint8_t)(modrm & 7U);
    if (out->op_class == 1 && b == 0x8f && reg_raw != 0U) return 0; // XOP prefix
    out->mod = mod;
    out->reg = (uint8_t)(reg_raw | ((out->rex & 4U) ? 8U : 0U));
    out->rm  = (uint8_t)(rm_raw  | ((out->rex & 1U) ? 8U : 0U));

    if (mod != 3U) {
        if (rm_raw == 4U) {
            if (pos >= max_len) return 0;
            uint8_t sib = code[pos++];
            uint8_t idx_raw  = (uint8_t)((sib >> 3) & 7U);
            uint8_t base_raw = (uint8_t)(sib & 7U);
            out->has_sib   = 1;
            out->sib_scale = (uint8_t)(1U << (sib >> 6));
            out->sib_index = (uint8_t)(idx_raw  | ((out->rex & 2U) ? 8U : 0U));
            out->sib_base  = (uint8_t)(base_raw | ((out->rex & 1U) ? 8U : 0U));
            if (mod == 0U && base_raw == 5U) {
                int32_t d = 0;
                if (!x86_read_i32(code, max_len, &pos, &d)) return 0;
                out->has_disp = 1;
                out->disp = d;
                out->mem_base = -1;
            } else {
                // Note: %r12 (base_raw==4, rex.B==1) ALWAYS uses SIB byte 0x24 with idx_raw==4, rex.X==0
                out->mem_base = (out->sib_index == 4U) ? (int8_t)out->sib_base : -1;
            }
        } else if (mod == 0U && rm_raw == 5U) {
            int32_t d = 0;
            if (!x86_read_i32(code, max_len, &pos, &d)) return 0;
            out->has_disp = 1;
            out->disp = d;
            out->is_rip_rel = 1;
            out->mem_base = -1;
        } else {
            out->mem_base = (int8_t)out->rm;
        }

        if (mod == 1U) {
            int8_t d = 0;
            if (!x86_read_i8(code, max_len, &pos, &d)) return 0;
            out->has_disp = 1;
            out->disp = d;
        } else if (mod == 2U) {
            int32_t d = 0;
            if (!x86_read_i32(code, max_len, &pos, &d)) return 0;
            out->has_disp = 1;
            out->disp = d;
        }
    }

    // Immediate operands for ModRM instructions
    if (out->op_class == 1) {
        if (b == 0x80 || b == 0x82 || b == 0x83 || b == 0xc0 || b == 0xc1 || b == 0xc6 || b == 0x6b) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        } else if (b == 0x81 || b == 0xc7 || b == 0x69) {
            if (out->pfx66 && !(out->rex & 8U)) {
                int16_t imm = 0;
                if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            } else {
                int32_t imm = 0;
                if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            }
        } else if (b == 0xf6 && (reg_raw == 0U || reg_raw == 1U)) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = (uint8_t)imm;
        } else if (b == 0xf7 && (reg_raw == 0U || reg_raw == 1U)) {
            if (out->pfx66 && !(out->rex & 8U)) {
                int16_t imm = 0;
                if (!x86_read_i16(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            } else {
                int32_t imm = 0;
                if (!x86_read_i32(code, max_len, &pos, &imm)) return 0;
                out->has_imm = 1;
                out->imm = imm;
            }
        } else if (b == 0xff && (reg_raw == 2U || reg_raw == 4U)) {
            out->is_branch = 1;
        }
    } else if (out->op_class == 2) {
        uint8_t op2 = out->op;
        if (op2 == 0x70 || op2 == 0x71 || op2 == 0x72 || op2 == 0x73 ||
            op2 == 0xa4 || op2 == 0xac || op2 == 0xba || op2 == 0xc2 ||
            op2 == 0xc4 || op2 == 0xc5 || op2 == 0xc6) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        }
    } else if (out->op_class == 4) {
        // 0f 3a instructions always carry imm8
        int8_t imm = 0;
        if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
        out->has_imm = 1;
        out->imm = imm;
    } else if (out->op_class == 5 || out->op_class == 6) {
        uint8_t vop = out->op;
        if (vex_map == 3U ||
            (vex_map == 1U && (vop == 0x70 || vop == 0x71 || vop == 0x72 || vop == 0x73 ||
                               vop == 0xc2 || vop == 0xc4 || vop == 0xc5 || vop == 0xc6))) {
            int8_t imm = 0;
            if (!x86_read_i8(code, max_len, &pos, &imm)) return 0;
            out->has_imm = 1;
            out->imm = imm;
        }
    }

    if (pos == 0 || pos > 15U) return 0;
    out->len = (uint8_t)pos;
    return 1;
}

// ============================================================================
// Windows Executable Memory & Trampoline / Patch Infrastructure
// ============================================================================
static uint8_t *fa_alloc_exec_page(uintptr_t near_addr, size_t size) {
    size_t rsz = (size + 4095ULL) & ~4095ULL;
    if (rsz == 0) rsz = 4096ULL;
    if (near_addr != 0) {
        uintptr_t lo = (near_addr > 0x60000000ULL) ? (near_addr - 0x60000000ULL) : 0x10000ULL;
        uintptr_t hi = near_addr + 0x60000000ULL;
        if (hi < near_addr) hi = ~0ULL - 0x10000ULL;
        uintptr_t cur = (lo + 0xFFFFULL) & ~0xFFFFULL;
        MEMORY_BASIC_INFORMATION mbi;
        while (cur < hi && VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi)) == sizeof(mbi)) {
            if (mbi.State == MEM_FREE && mbi.RegionSize >= rsz) {
                uintptr_t cand = ((uintptr_t)mbi.BaseAddress + 0xFFFFULL) & ~0xFFFFULL;
                if (cand >= (uintptr_t)mbi.BaseAddress &&
                    cand + rsz <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
                    void *p = VirtualAlloc((LPVOID)cand, rsz, MEM_RESERVE | MEM_COMMIT,
                                           PAGE_READWRITE);
                    if (p) return (uint8_t *)p;
                }
            }
            uintptr_t next = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
            if (next <= cur) break;
            cur = next;
        }
    }
    return (uint8_t *)VirtualAlloc(NULL, rsz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

static int fa_seal_code(void *page, size_t size) {
    DWORD old;
    return VirtualProtect(page, size, PAGE_EXECUTE_READ, &old) &&
           FlushInstructionCache(GetCurrentProcess(), page, size);
}

typedef struct {
    uintptr_t addr;
    uint8_t bytes[48];
    size_t size;
    int data;
} FaPatch;

static FaPatch fa_jump_patch(uintptr_t addr, uintptr_t target) {
    FaPatch p = {addr, {0xff, 0x25}, 14, 0};
    memcpy(p.bytes + 6, &target, sizeof(target));
    return p;
}

// Startup only. Prepare every affected page before changing any site, including
// the manager's vtable slot. Restore each page's own protection on every exit.
static int fa_apply_patches(const FaPatch *patches, size_t count) {
    struct { void *base; DWORD prot; } pages[512];
    size_t n = 0;
    int ok = 0;
    if (!count || count > 256) return 0;
    for (size_t i = 0; i < count; i++) {
        const FaPatch *p = patches + i;
        if (!p->addr || !p->size || p->size > sizeof(p->bytes) || p->addr > UINTPTR_MAX - p->size ||
            (p->data && (p->size != 8 || (p->addr & 7U)))) goto restore;
        for (size_t j = 0; j < i; j++) {
            if (p->addr < patches[j].addr + patches[j].size &&
                patches[j].addr < p->addr + p->size) goto restore;
        }
        uintptr_t last = (p->addr + p->size - 1) & ~4095ULL;
        for (uintptr_t page = p->addr & ~4095ULL; ; page += 4096) {
            size_t j = 0;
            while (j < n && pages[j].base != (void *)page) j++;
            if (j == n) {
                pages[n].base = (void *)page;
                DWORD prot = p->data ? PAGE_READWRITE : PAGE_EXECUTE_READWRITE;
                if (!VirtualProtect((void *)page, 4096, prot, &pages[n].prot)) goto restore;
                n++;
            }
            if (page == last) break;
        }
    }
    for (size_t i = 0; i < count; i++) {
        const FaPatch *p = patches + i;
        if (p->data) fa_atomic_store_u64((volatile uint64_t *)p->addr, fa_read_u64(p->bytes));
        else {
            memcpy((void *)p->addr, p->bytes, p->size);
            FlushInstructionCache(GetCurrentProcess(), (void *)p->addr, p->size);
        }
    }
    ok = 1;
#ifdef FA_TESTING
    if (GetEnvironmentVariableA("FA_TEST_HOOK_SITES", NULL, 0)) { // for tests/hook_targets.py
        for (size_t i = 0; i < count; i++) {
            char line[96];
            int len = snprintf(line, sizeof(line), "[FA HOOK SITE] 0x%llx %u %s\n",
                               (unsigned long long)(patches[i].addr - exe_base), (unsigned)patches[i].size,
                               patches[i].data ? "data" : "code");
            write_stderr_raw(line, (size_t)len);
        }
    }
#endif
restore:
    while (n) {
        DWORD ignored;
        n--;
        if (!VirtualProtect(pages[n].base, 4096, pages[n].prot, &ignored)) {
            static const char msg[] = "[FA-WIN] warn: unable to restore page protection\n";
            write_stderr_raw(msg, sizeof(msg) - 1);
        }
    }
    return ok;
}

static int fa_patch_entry_jmp(uintptr_t addr, void *target) {
    FaPatch p = fa_jump_patch(addr, (uintptr_t)target);
    return fa_apply_patches(&p, 1);
}

// All supported prologues are straight-line. Reject any control flow rather
// than relocating a branch into the overwritten part of the original code.
static void *fa_build_trampoline(uintptr_t addr, size_t func_len) {
    if (!addr || func_len < 14) return NULL;
    uint8_t *slot = fa_alloc_exec_page(addr, 4096);
    if (!slot) return NULL;
    size_t pos = 0;
    while (pos < 14) {
        X86Insn ins;
        const uint8_t *src = (const uint8_t *)(addr + pos);
        if (!x86_decode_insn(src, func_len - pos, &ins) || !ins.len || ins.is_branch ||
            ins.pfx_other || ins.has_lock) goto fail;
        memcpy(slot + pos, src, ins.len);
        if (ins.is_rip_rel) {
            if (!ins.has_disp || ins.has_imm || ins.len < 4) goto fail;
            uintptr_t target = addr + pos + ins.len + ins.disp;
            if (target - addr < 14) goto fail;
            intptr_t rel = (intptr_t)target - (intptr_t)(slot + pos + ins.len);
            if (rel < INT32_MIN || rel > INT32_MAX) goto fail;
            int32_t disp = (int32_t)rel;
            memcpy(slot + pos + ins.len - 4, &disp, 4);
        }
        pos += ins.len;
    }
    FaPatch back = fa_jump_patch((uintptr_t)(slot + pos), addr + pos);
    memcpy(slot + pos, back.bytes, back.size);
    if (fa_seal_code(slot, pos + back.size)) return slot;
fail:
    VirtualFree(slot, 0, MEM_RELEASE);
    return NULL;
}

// ============================================================================
// ElectricNetworkManager / ElectricSourceGroup Discovery (FA_EN_OPT / SPARSE / WINDOW)
// ============================================================================
static int fa_decode_win_upd(const uint8_t *code, size_t len, FaEnInfo *out);

static int fa_decode_win_enm_update(const uint8_t *code, size_t len, uintptr_t base, FaEnInfo *out) {
    if (!code || len < 0x380U || !out) return 0;
    int have_busy = 0, have_nets = 0, have_subs = 0, have_delta = 0;
    int have_sg = 0, have_gs = 0, have_parent = 0, have_gpd = 0, have_upd = 0;
    uint32_t busy_off = 0, nets_off = 0, subs_off = 0;
    uint32_t sgb_off = 0, sge_off = 0, gsb_off = 0, gse_off = 0;
    uint32_t sp_off = 0, np_off = 0;
    int32_t node_delta = 0;
    uintptr_t gpd_addr = 0, upd_addr = 0;

    int pending_gsb = -1, pending_sgb = -1;
    uint32_t last_cmp_disp = 0;
    int saw_sub_parent_cmp = 0;

    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) break;
        size_t next = pos + ins.len;

        // xchg [rcx + busy_off], al
        if (!have_busy && ins.op_class == 1 && ins.op == 0x86 && ins.mem_base == 1 &&
            ins.has_disp && ins.disp > 0 && ins.disp < 512) {
            busy_off = (uint32_t)ins.disp;
            have_busy = 1;
        }
        // lea rsi, [r13 + nets_off] (0x28)
        if (have_busy && !have_nets && ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
            ins.mem_base == 13 && ins.reg == 6 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            nets_off = (uint32_t)ins.disp;
            have_nets = 1;
        }
        // lea rax, [rdi + subs_off] (0x10) after nets_off
        if (have_nets && !have_subs && ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
            ins.mem_base == 7 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            subs_off = (uint32_t)ins.disp;
            have_subs = 1;
        }
        // lea r15, [rbx - 0x18]
        if (have_subs && !have_delta && ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
            ins.mem_base == 3 && ins.reg == 15 && ins.has_disp && ins.disp < 0 && ins.disp >= -128) {
            node_delta = ins.disp;
            have_delta = 1;
        }
        // mov r12, [r15 + sgb]; mov r13, [r15 + sge]
        if (have_delta && !have_sg && ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
            ins.mem_base == 15 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            if (ins.reg == 12) pending_sgb = ins.disp;
            else if (ins.reg == 13 && pending_sgb >= 0 && ins.disp == pending_sgb + 8) {
                sgb_off = (uint32_t)pending_sgb;
                sge_off = (uint32_t)ins.disp;
                have_sg = 1;
            }
        }
        // mov rcx, [r9 + gsb]; mov r8, [r9 + gse]
        if (have_sg && !have_gs && ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
            ins.mem_base == 9 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            if (ins.reg == 1) pending_gsb = ins.disp;
            else if (ins.reg == 8 && pending_gsb >= 0 && ins.disp == pending_gsb + 8) {
                gsb_off = (uint32_t)pending_gsb;
                gse_off = (uint32_t)ins.disp;
                have_gs = 1;
            }
        }
        // mov rax, [r15 + sp_off]; cmp [rdx + np_off], rax
        if (have_gs && !have_parent) {
            if (ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                ins.mem_base == 15 && ins.reg == 0 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                last_cmp_disp = (uint32_t)ins.disp;
                saw_sub_parent_cmp = 1;
            } else if (saw_sub_parent_cmp && ins.op_class == 1 && ins.op == 0x39 && (ins.rex & 8U) &&
                       ins.mem_base == 2 && ins.reg == 0 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
                sp_off = last_cmp_disp;
                np_off = (uint32_t)ins.disp;
                have_parent = 1;
            }
        }
        // First call after parent cmp: getProductionAndDemand; second loop call after next parent cmp: useProductionAndDemand
        if (have_parent && ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = (uintptr_t)((intptr_t)(base + next) + (intptr_t)ins.imm);
            if (!have_gpd && pc_in_exe_text(tgt)) {
                gpd_addr = tgt;
                have_gpd = 1;
            } else if (have_gpd && !have_upd && tgt != gpd_addr && pc_in_exe_text(tgt)) {
                uint32_t tlen = exe_full_function_size(tgt);
                FaEnInfo probe;
                memset(&probe, 0, sizeof(probe));
                if (tlen >= 0x60U && fa_decode_win_upd((const uint8_t *)tgt, tlen, &probe)) {
                    upd_addr = tgt;
                    have_upd = 1;
                    break;
                }
            }
        }
        pos = next;
    }

    if (!have_busy || !have_nets || !have_subs || !have_delta || !have_sg ||
        !have_gs || !have_parent || !have_gpd || !have_upd) {
        return 0;
    }
    if (sp_off != np_off || (int32_t)np_off + node_delta < 0 ||
        ((nets_off | subs_off | sgb_off | gsb_off | sp_off | (uint32_t)node_delta) & 7U)) return 0;
    out->mgr_busy_off     = busy_off;
    out->mgr_nets_off     = nets_off;
    out->net_subs_off     = subs_off;
    out->sub_node_delta   = node_delta;
    out->sub_grps_beg_off = sgb_off;
    out->sub_grps_end_off = sge_off;
    out->sub_parent_off   = sp_off;
    // In ENM::update, node_parent_off is relative to sub_obj (same as sp_off); store relative to sub_node
    out->node_parent_off  = (uint32_t)((int32_t)np_off + node_delta);
    out->grp_subs_beg_off = gsb_off;
    out->grp_subs_end_off = gse_off;
    out->get_prod_demand_addr = gpd_addr;
    out->use_prod_demand_addr = upd_addr;
    out->enm_valid = 1;
    return 1;
}

static int fa_decode_win_esg_gd(const uint8_t *code, size_t len, FaEnInfo *out) {
    if (!code || len < 0x80U || !out) return 0;
    int have_da = 0, have_dr = 0, have_vb = 0, have_lim = 0, have_dt = 0;
    int have_sb = 0, have_se = 0, have_buf = 0, have_stride = 0;
    uint32_t da_off = 0, dr_off = 0, vb_off = 0, lim_off = 0, dt_off = 0;
    uint32_t sb_off = 0, se_off = 0, buf_off = 0, stride = 0;

    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) break;
        size_t next = pos + ins.len;

        // cmp BYTE PTR [rcx + da_off], 0 (0x90)
        if (!have_da && ins.op_class == 1 && ins.op == 0x80 && ins.reg == 7 &&
            ins.mem_base == 1 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            da_off = (uint32_t)ins.disp;
            have_da = 1;
        }
        // movsd xmm7, [rcx + dr_off] (0x58)
        else if (have_da && !have_dr && ins.op_class == 2 && ins.op == 0x10 && ins.pfx_rep == 0xf2 &&
                 ins.mem_base == 1 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            dr_off = (uint32_t)ins.disp;
            have_dr = 1;
        }
        // cmp BYTE PTR [rcx + vb_off], 0 (0x61)
        else if (have_dr && !have_vb && ins.op_class == 1 && ins.op == 0x80 && ins.reg == 7 &&
                 ins.mem_base == 1 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            vb_off = (uint32_t)ins.disp;
            have_vb = 1;
        }
        // mov rdi, [rcx + sb_off]; mov rsi, [rcx + se_off]
        else if (have_vb && !have_se && ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
                 ins.mem_base == 1 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            if (!have_sb) { sb_off = (uint32_t)ins.disp; have_sb = 1; }
            else if ((uint32_t)ins.disp + 8U == sb_off) { se_off = sb_off; sb_off = (uint32_t)ins.disp; have_se = 1; }
            else if ((uint32_t)ins.disp == sb_off + 8U) { se_off = (uint32_t)ins.disp; have_se = 1; }
        }
        // movsd xmm0, [rdi + buf_off] (0x20)
        else if (have_se && !have_buf && ins.op_class == 2 && ins.op == 0x10 && ins.pfx_rep == 0xf2 &&
                 ins.mem_base == 7 && ins.has_disp && ins.disp >= 0 && ins.disp < 128 &&
                 ins.reg == 0) {
            buf_off = (uint32_t)ins.disp;
            have_buf = 1;
        }
        // add rdi, 0x30 (stride)
        else if (have_buf && !have_stride && ins.op_class == 1 && ins.op == 0x83 &&
                 ins.reg == 0 && ins.rm == 7 && ins.has_imm && ins.imm >= 32 && ins.imm <= 128) {
            stride = (uint32_t)ins.imm;
            have_stride = 1;
        }
        // movsd [rbx + dt_off], xmm6 (0x88)
        else if (have_stride && !have_dt && ins.op_class == 2 && ins.op == 0x11 && ins.pfx_rep == 0xf2 &&
                 ins.mem_base == 3 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            dt_off = (uint32_t)ins.disp;
            have_dt = 1;
        }
        // movsd xmm0, [rcx + lim_off] (0x48)
        else if (have_dt && !have_lim && ins.op_class == 2 && ins.op == 0x10 && ins.pfx_rep == 0xf2 &&
                 ins.mem_base == 1 && ins.has_disp && ins.disp > 0 && ins.disp < 256) {
            lim_off = (uint32_t)ins.disp;
            have_lim = 1;
            break;
        }
        pos = next;
    }

    if (!have_da || !have_dr || !have_vb || !have_lim || !have_dt ||
        !have_sb || !have_se || !have_buf || !have_stride) {
        return 0;
    }
    // The four-lane kernels load a pair of doubles from each 48-byte record.
    if (stride != 48 || buf_off > 32 || (buf_off & 7U) || da_off == vb_off) return 0;
    const uint32_t fields[] = {dr_off, lim_off, dt_off, sb_off, se_off};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if ((fields[i] & 7U) || da_off - fields[i] < 8U || vb_off - fields[i] < 8U) return 0;
        for (size_t j = 0; j < i; j++) if (fields[i] == fields[j]) return 0;
    }
    out->drain_applied_off = da_off;
    out->drain_off         = dr_off;
    out->var_buf_off       = vb_off;
    out->limit_off         = lim_off;
    out->sources_beg_off   = sb_off;
    out->sources_end_off   = se_off;
    out->demand_total_off  = dt_off;
    out->src_buf_off       = buf_off;
    out->src_stride        = stride;
    return 1;
}

static int fa_decode_win_esg_ud(const uint8_t *code, size_t len, uintptr_t base, FaEnInfo *out) {
    if (!code || len < 0x180U || !out) return 0;
    int have_id = 0, have_add = 0;
    uint32_t id_off = 0;
    uintptr_t add_fn = 0;

    // Scan from the end backwards conceptually via forward scan tracking last lea rdx, [rbx + id_off] before call
    uint32_t last_lea_disp = 0;
    int saw_lea = 0;
    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) break;
        size_t next = pos + ins.len;
        if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) &&
            ins.mem_base == 3 && ins.reg == 2 && ins.has_disp && ins.disp >= 0 && ins.disp < 64) {
            last_lea_disp = (uint32_t)ins.disp;
            saw_lea = 1;
        } else if (saw_lea && ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = (uintptr_t)((intptr_t)(base + next) + (intptr_t)ins.imm);
            if (pc_in_exe_text(tgt)) {
                id_off = last_lea_disp;
                add_fn = tgt;
                have_id = 1;
                have_add = 1;
            }
            saw_lea = 0;
        }
        pos = next;
    }
    if (!have_id || !have_add) return 0;
    out->stats_id_off = id_off;
    out->stats_add_fn = add_fn;
    return 1;
}

// Both priority switches use the PE base in rcx, an unsigned priority in
// eax, and a table of 32-bit RVAs. Require the complete dispatch sequence.
static uintptr_t fa_priority_table(const uint8_t *code, size_t len, unsigned reg,
                                   uint32_t *prio_off, uint32_t *pmax) {
    int stage = 0;
    uintptr_t table = 0;
    for (size_t pos = 0; pos < len && pos < 128;) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || !ins.len) return 0;
        pos += ins.len;
        if (stage == 0 && ins.op_class == 2 && ins.op == 0xb6 && ins.reg == 0 &&
            ins.mem_base == 1 && ins.disp > 0 && ins.disp < 256) {
            *prio_off = (uint32_t)ins.disp;
            stage++;
        } else if (stage == 1 && ins.op_class == 1 && ins.op == 0x83 && ins.mod == 3 &&
                   ins.reg == 7 && ins.rm == 0 && ins.imm >= 4 && ins.imm <= 15) {
            *pmax = (uint32_t)ins.imm;
            stage++;
        } else if (stage == 2 && ins.op_class == 2 && ins.op == 0x87 && ins.has_imm) {
            stage++;
        } else if (stage == 3 && ins.op_class == 1 && ins.op == 0x8d && ins.is_rip_rel &&
                   ins.reg == 1 && (ins.rex & 8U) && (uintptr_t)code + pos + ins.disp == exe_base) {
            stage++;
        } else if (stage == 4 && ins.op_class == 1 && ins.op == 0x8b && ins.reg == reg &&
                   !(ins.rex & 8U) && ins.has_sib && ins.sib_base == 1 && ins.sib_index == 0 &&
                   ins.sib_scale == 4 && ins.disp > 0) {
            table = exe_base + (uint32_t)ins.disp;
            if (!exe_text_range(table, (*pmax + 1U) * 4U)) return 0;
            stage++;
        } else if (stage == 5) {
            if (ins.op_class != 1 || ins.op != 0x03 || ins.mod != 3 || !(ins.rex & 8U) ||
                ins.reg != reg || ins.rm != 1) return 0;
            stage++;
        } else if (stage == 6) {
            return ins.op_class == 1 && ins.op == 0xff && ins.mod == 3 &&
                   ins.reg == 4 && ins.rm == reg ? table : 0;
        }
    }
    return 0;
}

static int fa_decode_win_gpd(const uint8_t *code, size_t len, uintptr_t base, FaEnInfo *out) {
    if (!code || len < 0x60U || !out) return 0;
    uint32_t prio_off = 0, pmax = 0;
    uintptr_t jt_addr = fa_priority_table(code, len, 8, &prio_off, &pmax);
    if (!jt_addr) return 0;

    uint32_t gd_mask = 0U, nc_mask = 0U;
    uintptr_t gd_addr = 0;
    for (uint32_t p = 0; p <= pmax; p++) {
        uint32_t rva = fa_read_u32((const uint8_t *)jt_addr + (size_t)p * 4U);
        uintptr_t tgt = exe_base + rva;
        if (tgt < base || tgt >= base + len) return 0;
        const uint8_t *tp = (const uint8_t *)tgt;
        // mov rcx, rdi (48 8b cf); call getDemand/getProduction (e8 rel32)
        if (base + len - tgt >= 8 && tp[0] == 0x48 && tp[1] == 0x8b && tp[2] == 0xcf && tp[3] == 0xe8) {
            int32_t rel = (int32_t)fa_read_u32(tp + 4);
            uintptr_t ct = (uintptr_t)((intptr_t)(tgt + 8U) + (intptr_t)rel);
            if (!pc_in_exe_text(ct)) return 0;
            if (p <= 1U) {
                if (gd_addr == 0) gd_addr = ct;
                if (ct != gd_addr) return 0;
                gd_mask |= (1U << p);
            } else if (p <= 3U) {
                // prio 2,3 call getProduction (pure read, no side effects)
                nc_mask |= (1U << p);
            }
        } else {
            // Higher priorities may call other update functions. End a
            // speculative window here even if their first block has no call.
            if (p < 2) return 0;
        }
    }
    if (!gd_addr || gd_mask != 3U) return 0;
    out->gd_addr          = gd_addr;
    out->grp_prio_off     = prio_off;
    out->prio_max         = pmax;
    out->prio_gd_mask     = gd_mask;
    out->prio_nocall_mask = nc_mask;
    out->win_valid        = 1;
    return 1;
}

static int fa_decode_win_upd(const uint8_t *code, size_t len, FaEnInfo *out) {
    if (!code || len < 0x60U || !out) return 0;
    uint32_t prio_off = 0, pmax = 0;
    uintptr_t jt_addr = fa_priority_table(code, len, 9, &prio_off, &pmax);
    if (!jt_addr || (out->win_valid && (out->grp_prio_off != prio_off || out->prio_max != pmax))) return 0;

    uintptr_t ud_addr = 0;
    for (uint32_t p = 0; p < 2U; p++) {
        uint32_t rva = fa_read_u32((const uint8_t *)jt_addr + (size_t)p * 4U);
        uintptr_t tgt = exe_base + rva;
        if (tgt < (uintptr_t)code || tgt > (uintptr_t)code + len - 13U) return 0;
        const uint8_t *tp = (const uint8_t *)tgt;
        // movsd xmm1, [rdx + off]; mov rcx, rbx; call useDemand
        if (tp[0] == 0xf2 && tp[1] == 0x0f && tp[2] == 0x10 && tp[3] == 0x4a &&
            tp[5] == 0x48 && tp[6] == 0x8b && tp[7] == 0xcb && tp[8] == 0xe8) {
            int32_t rel = (int32_t)fa_read_u32(tp + 9);
            uintptr_t ct = (uintptr_t)((intptr_t)(tgt + 13U) + (intptr_t)rel);
            if (!pc_in_exe_text(ct)) return 0;
            if (ud_addr == 0) ud_addr = ct;
            else if (ct != ud_addr) return 0;
        } else {
            return 0;
        }
    }
    if (!ud_addr) return 0;
    out->ud_addr = ud_addr;
    return 1;
}

static int discover_en(FaEnInfo *out) {
    memset(out, 0, sizeof(*out));
    ExeVtable vt[4];
    int n = exe_class_vtables(".?AVElectricNetworkManager@@", vt, 4);
    for (int i = 0; i < n; i++) {
        uintptr_t *slots = (uintptr_t *)vt[i].vt;
        for (int k = 0; k < 8 && pc_in_exe_text(slots[k]); k++) {
            uint32_t flen = exe_full_function_size(slots[k]);
            if (flen < 0x380U || flen > 0x1000U) continue;
            FaEnInfo tmp;
            memset(&tmp, 0, sizeof(tmp));
            if (!fa_decode_win_enm_update((const uint8_t *)slots[k], flen, slots[k], &tmp)) continue;
            uint32_t gpd_len = exe_full_function_size(tmp.get_prod_demand_addr);
            uint32_t upd_len = exe_full_function_size(tmp.use_prod_demand_addr);
            if (!gpd_len || !upd_len) continue;
            if (!fa_decode_win_gpd((const uint8_t *)tmp.get_prod_demand_addr, gpd_len, tmp.get_prod_demand_addr, &tmp)) continue;
            if (!fa_decode_win_upd((const uint8_t *)tmp.use_prod_demand_addr, upd_len, &tmp)) continue;
            uint32_t gd_len = exe_full_function_size(tmp.gd_addr);
            uint32_t ud_len = exe_full_function_size(tmp.ud_addr);
            if (!gd_len || !ud_len) continue;
            if (!fa_decode_win_esg_gd((const uint8_t *)tmp.gd_addr, gd_len, &tmp)) continue;
            if (!fa_decode_win_esg_ud((const uint8_t *)tmp.ud_addr, ud_len, tmp.ud_addr, &tmp)) continue;
            tmp.enm_update_addr = slots[k];
            tmp.enm_vtable_slot = &slots[k];
            tmp.enm_len         = flen;
            tmp.gd_len          = gd_len;
            tmp.ud_len          = ud_len;
            tmp.valid           = 1;
            *out = tmp;
            return 1;
        }
    }
    return 0;
}

// ============================================================================
// EntityOrderList::update Discovery (FA_EOL_OPT)
// ============================================================================
static uintptr_t exe_vtable_slot_for_class(const char *rtti_name, uint32_t expected_off, uint32_t slot_idx) {
    ExeVtable vt[8];
    int n = exe_class_vtables(rtti_name, vt, 8);
    for (int i = 0; i < n; i++) {
        if (vt[i].offset != expected_off) continue;
        uintptr_t *slots = (uintptr_t *)vt[i].vt;
        if (pc_in_exe_text(slots[slot_idx])) return slots[slot_idx];
    }
    return 0;
}

static int fa_func_calls_target(uintptr_t fn, uint32_t len, uintptr_t target) {
    const uint8_t *code = (const uint8_t *)fn;
    for (uint32_t off = 0; off + 5U <= len; off++) {
        if (code[off] == 0xe8) {
            int32_t rel = (int32_t)fa_read_u32(code + off + 1);
            uintptr_t tgt = (uintptr_t)((intptr_t)(fn + off + 5U) + (intptr_t)rel);
            if (tgt == target) return 1;
        }
    }
    return 0;
}

static uintptr_t fa_first_direct_call(uintptr_t fn, uint32_t len) {
    const uint8_t *code = (const uint8_t *)fn;
    size_t pos = 0;
    while (pos < len && pos < 128U) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) break;
        if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm) {
            uintptr_t tgt = (uintptr_t)((intptr_t)(fn + pos + ins.len) + (intptr_t)ins.imm);
            if (pc_in_exe_text(tgt)) return tgt;
        }
        pos += ins.len;
    }
    return 0;
}

static int discover_eol(FaEolInfo *out, FaEolSyms *syms) {
    memset(out, 0, sizeof(*out));
    memset(syms, 0, sizeof(*syms));

    syms->inserter_upd   = exe_vtable_slot_for_class(".?AVInserter@@",          0xb0U, 6U);
    syms->crafting_upd   = exe_vtable_slot_for_class(".?AVAssemblingMachine@@", 0xb0U, 6U);
    uintptr_t fur_upd    = exe_vtable_slot_for_class(".?AVFurnace@@",           0xb0U, 6U);
    syms->lab_upd        = exe_vtable_slot_for_class(".?AVLab@@",               0xb0U, 6U);
    syms->asteroid_upd   = exe_vtable_slot_for_class(".?AVAsteroid@@",          0xb0U, 6U);
    syms->projectile_upd = exe_vtable_slot_for_class(".?AVProjectile@@",        0x80U, 6U);
    syms->acoll_upd      = exe_vtable_slot_for_class(".?AVAsteroidCollector@@", 0xb0U, 6U);
    syms->radar_upd      = exe_vtable_slot_for_class(".?AVRadar@@",             0xb0U, 6U);

    if (!syms->inserter_upd || !syms->crafting_upd || fur_upd != syms->crafting_upd ||
        !syms->lab_upd || !syms->asteroid_upd || !syms->projectile_upd ||
        !syms->acoll_upd || !syms->radar_upd) {
        return 0;
    }
    uint32_t lab_upd_len = exe_full_function_size(syms->lab_upd);
    uint32_t ast_upd_len = exe_full_function_size(syms->asteroid_upd);
    if (!lab_upd_len || !ast_upd_len) return 0;
    syms->lab_perf     = fa_first_direct_call(syms->lab_upd, lab_upd_len);
    syms->ast_check_fn = fa_first_direct_call(syms->asteroid_upd, ast_upd_len);
    if (!syms->lab_perf || !syms->ast_check_fn) return 0;

    // Scan executable sections for EntityOrderList::update calling inserter/crafting/projectile/acoll/radar
    for (int s = 0; s < exe_x_count; s++) {
        uintptr_t p = exe_x_start[s];
        uintptr_t end = exe_x_end[s];
        for (; p + 5U <= end; p++) {
            if (*(const uint8_t *)p != 0xe8) continue;
            int32_t rel = (int32_t)fa_read_u32((const uint8_t *)p + 1);
            uintptr_t tgt = (uintptr_t)((intptr_t)(p + 5U) + (intptr_t)rel);
            if (tgt != syms->inserter_upd) continue;
            const RUNTIME_FUNCTION *rf = exe_function_at(p);
            if (!rf) continue;
            uintptr_t fn = exe_base + rf->BeginAddress;
            uint32_t flen = exe_full_function_size(fn);
            if (flen < 4096U) continue;
            if (fa_func_calls_target(fn, flen, syms->crafting_upd) &&
                fa_func_calls_target(fn, flen, syms->projectile_upd) &&
                fa_func_calls_target(fn, flen, syms->acoll_upd) &&
                fa_func_calls_target(fn, flen, syms->radar_upd)) {
                out->addr = fn;
                out->func_len = flen;
                break;
            }
        }
        if (out->addr) break;
    }
    if (!out->addr) return 0;

    // Find standalone Lab and Asteroid helper functions called by EntityOrderList::update
    const uint8_t *code = (const uint8_t *)out->addr;
    for (uint32_t off = 0; off + 5U <= out->func_len; off++) {
        if (code[off] != 0xe8) continue;
        int32_t rel = (int32_t)fa_read_u32(code + off + 1);
        uintptr_t tgt = (uintptr_t)((intptr_t)(out->addr + off + 5U) + (intptr_t)rel);
        if (!pc_in_exe_text(tgt)) continue;
        uint32_t tlen = exe_full_function_size(tgt);
        if (tlen < 0x100U || tlen > 0x600U) continue;
        if (!out->lab_helper_addr && fa_func_calls_target(tgt, tlen, syms->lab_perf)) {
            out->lab_helper_addr = tgt;
            out->lab_helper_len  = tlen;
        } else if (!out->ast_helper_addr && fa_func_calls_target(tgt, tlen, syms->ast_check_fn)) {
            out->ast_helper_addr = tgt;
            out->ast_helper_len  = tlen;
        }
        if (out->lab_helper_addr && out->ast_helper_addr) break;
    }

    out->valid = 1;
    return 1;
}

// ============================================================================
// Radar::scanSector & Util::mortonIndex Discovery (FA_RADAR_OPT / FA_RADAR_SCAN)
// ============================================================================
static uint32_t fa_measure_leaf_func_len(uintptr_t fn) {
    if (!exe_text_range(fn, 256)) return 0;
    const uint8_t *code = (const uint8_t *)fn;
    size_t pos = 0;
    while (pos < 256U) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, 256U - pos, &ins) || ins.len == 0) return 0;
        pos += ins.len;
        if (ins.is_ret) return (uint32_t)pos;
    }
    return 0;
}

static int fa_decode_morton_index(uintptr_t addr, uint32_t len, FaRadarInfo *out) {
    if (!addr || len < 47U || len > 256U || !out) return 0;
    const uint8_t *code = (const uint8_t *)addr;
    int table_loads = 0;
    uintptr_t table_addr = 0;
    size_t pos = 0;
    while (pos < len) {
        X86Insn ins;
        if (!x86_decode_insn(code + pos, len - pos, &ins) || ins.len == 0) return 0;
        size_t next = pos + ins.len;
        if (ins.op_class == 1 && ins.op == 0x8d && (ins.rex & 8U) && ins.is_rip_rel && ins.has_disp) {
            table_addr = (uintptr_t)((intptr_t)(addr + next) + (intptr_t)ins.disp);
        } else if (table_addr && ins.op_class == 1 && (ins.op == 0x8b || ins.op == 0x0b) &&
                   ins.has_sib && ins.sib_base == 10 && ins.sib_scale == 8) {
            table_loads++;
        }
        pos = next;
    }
    if (!table_addr || table_loads != 8) return 0;
    // Check table bounds only (table lives in BSS and is populated by CRT init after DllMain)
    if (table_addr - exe_base >= exe_image_size ||
        exe_image_size - (table_addr - exe_base) < 256U * 8U) {
        return 0;
    }
    out->addr       = addr;
    out->func_len   = len;
    out->table_addr = table_addr;
    out->valid      = 1;
    return 1;
}

static uintptr_t fa_find_radar_scan_sector(void) {
    uintptr_t radar_upd = exe_vtable_slot_for_class(".?AVRadar@@", 0xb0U, 6U);
    if (!radar_upd) return 0;
    uint32_t upd_len = exe_full_function_size(radar_upd);
    if (upd_len < 64U) return 0;
    const uint8_t *code = (const uint8_t *)radar_upd;
    for (uint32_t off = 0; off + 5U <= upd_len; off++) {
        if (code[off] != 0xe8) continue;
        int32_t rel = (int32_t)fa_read_u32(code + off + 1);
        uintptr_t tgt = (uintptr_t)((intptr_t)(radar_upd + off + 5U) + (intptr_t)rel);
        if (!pc_in_exe_text(tgt)) continue;
        uint32_t tlen = exe_full_function_size(tgt);
        if (tlen < 0x200U || tlen > 0x800U) continue;
        // Verify CircleIterator::directions reference and mortonIndex call followed by shr rdx, 6
        const uint8_t *sc = (const uint8_t *)tgt;
        int has_dirs = 0, has_morton = 0;
        size_t pos = 0;
        while (pos < tlen) {
            X86Insn ins;
            if (!x86_decode_insn(sc + pos, tlen - pos, &ins) || ins.len == 0) break;
            size_t next = pos + ins.len;
            if (ins.op_class == 1 && ins.op == 0x8d && ins.is_rip_rel && ins.has_disp) {
                uintptr_t da = (uintptr_t)((intptr_t)(tgt + next) + (intptr_t)ins.disp);
                if (da - exe_base < exe_image_size && exe_image_size - (da - exe_base) >= 32U) {
                    static const int32_t exp_dirs[8] = { 1, 0, 0, 1, -1, 0, 0, -1 };
                    if (memcmp((const void *)da, exp_dirs, sizeof(exp_dirs)) == 0) {
                        has_dirs = 1;
                    }
                }
            }
            if (ins.op_class == 1 && ins.op == 0xe8 && ins.has_imm && next + 7U <= tlen) {
                if (sc[next] == 0x48 && sc[next + 1] == 0x8b && sc[next + 2] == 0xd0 &&
                    sc[next + 3] == 0x48 && sc[next + 4] == 0xc1 && sc[next + 5] == 0xea && sc[next + 6] == 0x06) {
                    has_morton = 1;
                }
            }
            pos = next;
        }
        if (has_dirs && has_morton) return tgt;
    }
    return 0;
}

static int discover_radar(FaRadarInfo *out) {
    memset(out, 0, sizeof(*out));
    uintptr_t scan = fa_find_radar_scan_sector();
    if (!scan) return 0;
    uint32_t slen = exe_full_function_size(scan);
    const uint8_t *sc = (const uint8_t *)scan;
    for (uint32_t off = 0; off + 12U <= slen; off++) {
        if (sc[off] == 0xe8 &&
            sc[off + 5] == 0x48 && sc[off + 6] == 0x8b && sc[off + 7] == 0xd0 &&
            sc[off + 8] == 0x48 && sc[off + 9] == 0xc1 && sc[off + 10] == 0xea && sc[off + 11] == 0x06) {
            int32_t rel = (int32_t)fa_read_u32(sc + off + 1);
            uintptr_t morton = (uintptr_t)((intptr_t)(scan + off + 5U) + (intptr_t)rel);
            uint32_t mlen = fa_measure_leaf_func_len(morton);
            if (fa_decode_morton_index(morton, mlen, out)) return 1;
        }
    }
    return 0;
}

static int discover_radar_scan(FaRadarScanInfo *out) {
    memset(out, 0, sizeof(*out));
    uintptr_t scan = fa_find_radar_scan_sector();
    if (!scan) return 0;
    uint32_t slen = exe_full_function_size(scan);
    if (slen < 0x200U || slen > 0x800U) return 0;
    const uint8_t *sc = (const uint8_t *)scan;

    int have_hook = 0, have_sel = 0, have_miss = 0, have_req = 0;
    uintptr_t hook_addr = 0, sel_exit = 0, miss_exit = 0, req_addr = 0;
    uint32_t radar_slot = 0, chart_slot = 0, radius_slot = 0, sel_slot = 0, miss_slot = 0;
    uint32_t ent_surf_off = 0, surf_idx_off = 0, surf_mgs_off = 0, mgs_w_off = 0, mgs_h_off = 0;
    uint32_t chart_req_beg = 0, chart_req_end = 0, chart_cols = 0, chart_xlo = 0, chart_xhi = 0;

    size_t pos = 0;
    while (pos < slen) {
        X86Insn ins;
        if (!x86_decode_insn(sc + pos, slen - pos, &ins) || ins.len == 0) break;
        size_t next = pos + ins.len;

        // First test eax, eax; js sel_exit -> hook_addr is right after js!
        if (!have_hook && pos >= 2U && sc[pos - 2] == 0x85 && sc[pos - 1] == 0xc0 &&
            ins.op_class == 2 && ins.op == 0x88 && ins.has_imm) {
            sel_exit = (uintptr_t)((intptr_t)(scan + next) + (intptr_t)ins.imm);
            hook_addr = scan + next;
            have_hook = 1;
            have_sel = 1;
        }
        // mov [rsp + chart_slot], rax (0xd8) right after first getChartSafe call
        if (!chart_slot && ins.op_class == 1 && ins.op == 0x89 && (ins.rex & 8U) &&
            ins.mem_base == 4 && ins.reg == 0 && ins.has_disp && ins.disp >= 0x80 && ins.disp < 0x200) {
            chart_slot = (uint32_t)ins.disp;
        }
        // mov [rsp + radius_slot], eax (0xc8)
        if (!radius_slot && chart_slot && ins.op_class == 1 && ins.op == 0x89 && !(ins.rex & 8U) &&
            ins.mem_base == 4 && ins.reg == 0 && ins.has_disp && ins.disp >= 0x80 && ins.disp < 0x200) {
            radius_slot = (uint32_t)ins.disp;
        }
        // mov [rsp + sel_slot], r14d (0xd0)
        if (!sel_slot && ins.op_class == 1 && ins.op == 0x89 && !(ins.rex & 8U) &&
            ins.mem_base == 4 && ins.reg == 14 && ins.has_disp && ins.disp >= 0x80 && ins.disp < 0x200) {
            sel_slot = (uint32_t)ins.disp;
        }
        // mov [rsp + radar_slot], rcx at prologue (0xc0)
        if (!have_hook && !radar_slot && ins.op_class == 1 && ins.op == 0x89 && (ins.rex & 8U) &&
            ins.mem_base == 4 && ins.reg == 1 && ins.has_disp && ins.disp >= 0x80 && ins.disp < 0x200) {
            radar_slot = (uint32_t)ins.disp;
        }
        // Inside hook block: mov rax, [rsp + radar_slot]; mov rax, [rax + ent_surf_off]; mov rcx, [rax + surf_mgs_off]; mov eax, [rcx + mgs_w_off]
        if (have_hook && !radar_slot && scan + pos == hook_addr &&
            ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) && ins.mem_base == 4 && ins.has_disp) {
            radar_slot = (uint32_t)ins.disp;
        }
        if (have_hook && radar_slot && !ent_surf_off &&
            ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) && ins.mem_base == 0 && ins.has_disp && ins.disp > 0) {
            ent_surf_off = (uint32_t)ins.disp;
        }
        if (have_hook && ent_surf_off && !surf_mgs_off &&
            ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) && ins.mem_base == 0 && ins.reg == 1 && ins.has_disp && ins.disp > 0) {
            surf_mgs_off = (uint32_t)ins.disp;
        }
        if (have_hook && surf_mgs_off && !mgs_w_off &&
            ins.op_class == 1 && ins.op == 0x8b && !(ins.rex & 8U) && ins.mem_base == 1 && ins.reg == 0 && ins.has_disp && ins.disp > 0) {
            mgs_w_off = (uint32_t)ins.disp;
        }
        if (have_hook && mgs_w_off && !mgs_h_off &&
            ins.op_class == 1 && ins.op == 0x8b && !(ins.rex & 8U) && ins.mem_base == 1 && ins.reg == 14 && ins.has_disp && ins.disp > 0) {
            mgs_h_off = (uint32_t)ins.disp;
        }
        // mov edx, [rdx + surf_idx_off] (0x28)
        if (!surf_idx_off && ins.op_class == 1 && ins.op == 0x8b && !(ins.rex & 8U) &&
            ins.mem_base == 2 && ins.reg == 2 && ins.has_disp && ins.disp > 0 && ins.disp < 0x100) {
            surf_idx_off = (uint32_t)ins.disp;
        }
        // chart_req_beg_off (0x58), chart_req_end_off (0x60)
        if (have_hook && !chart_req_beg && ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
            ins.mem_base == 9 && ins.reg == 1 && ins.has_disp && ins.disp > 0 && ins.disp < 0x100) {
            chart_req_beg = (uint32_t)ins.disp;
        }
        if (chart_req_beg && !chart_req_end && ins.op_class == 1 && ins.op == 0x8b && (ins.rex & 8U) &&
            ins.mem_base == 9 && ins.reg == 0 && ins.has_disp && ins.disp >= 0 && (uint32_t)ins.disp == chart_req_beg + 8U) {
            chart_req_end = (uint32_t)ins.disp;
        }
        // chart_xlo_off (0x20), chart_xhi_off (0x24), chart_cols_off (0x18)
        if (chart_req_end && !chart_xlo && ins.op_class == 1 && ins.op == 0x63 && (ins.rex & 8U) &&
            ins.mem_base == 9 && ins.reg == 0 && ins.has_disp && ins.disp > 0 && ins.disp < 0x80) {
            chart_xlo = (uint32_t)ins.disp;
        }
        if (chart_xlo && !chart_xhi && ins.op_class == 1 && ins.op == 0x3b &&
            ins.mem_base == 9 && ins.reg == 6 && ins.has_disp && ins.disp >= 0 && (uint32_t)ins.disp == chart_xlo + 4U) {
            chart_xhi = (uint32_t)ins.disp;
        }
        if (chart_xhi && !chart_cols && ins.op_class == 1 && ins.op == 0x03 && (ins.rex & 8U) &&
            ins.mem_base == 9 && ins.reg == 2 && ins.has_disp && ins.disp > 0 && ins.disp < 0x80) {
            chart_cols = (uint32_t)ins.disp;
        }
        // missing_exit: first mov r8d, r10d; lea rdx, [rsp+miss_slot]; mov rcx, r9; call req_addr (after sel_exit)
        if (have_sel && !have_miss && scan + pos > sel_exit &&
            pos + 16U <= slen &&
            sc[pos] == 0x45 && sc[pos + 1] == 0x8b && sc[pos + 2] == 0xc2 &&
            sc[pos + 3] == 0x48 && sc[pos + 4] == 0x8d && sc[pos + 5] == 0x54 && sc[pos + 6] == 0x24 &&
            sc[pos + 8] == 0x49 && sc[pos + 9] == 0x8b && sc[pos + 10] == 0xc9 &&
            sc[pos + 11] == 0xe8) {
            miss_exit = scan + pos;
            miss_slot = sc[pos + 7];
            int32_t rel = (int32_t)fa_read_u32(sc + pos + 12);
            req_addr = (uintptr_t)((intptr_t)(miss_exit + 16U) + (intptr_t)rel);
            have_miss = 1;
            have_req = pc_in_exe_text(req_addr);
        }
        pos = next;
    }

    if (!have_hook || !have_sel || !have_miss || !have_req ||
        !radar_slot || !chart_slot || !radius_slot || !sel_slot || !miss_slot ||
        !ent_surf_off || !surf_idx_off || !surf_mgs_off || !mgs_w_off || !mgs_h_off ||
        !chart_req_beg || !chart_req_end || !chart_cols || !chart_xlo || !chart_xhi) {
        return 0;
    }

    // The bridge reads the caller's four home slots above the return
    // address. Verify the saved radar pointer, eight pushes and local frame.
    static const uint8_t frame[] = {
        0x48,0x89,0x4c,0x24,0x08, 0x53,0x55,0x56,0x57,
        0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57, 0x48,0x83,0xec
    };
    if (memcmp(sc, frame, sizeof(frame)) || sc[sizeof(frame)] >= 128 ||
        sc[sizeof(frame)] % 16 != 8 || radar_slot != 8U * 8 + sc[sizeof(frame)] + 8U ||
        radius_slot != radar_slot + 8 || sel_slot != radius_slot + 8 || chart_slot != sel_slot + 8 ||
        miss_slot < 32 || (miss_slot & 7U) || miss_slot + 8 > sc[sizeof(frame)] ||
        (ent_surf_off & 7U) || (surf_mgs_off & 7U) || mgs_h_off != mgs_w_off + 4 ||
        chart_cols + 8 != chart_xlo || (chart_req_beg & 7U) ||
        hook_addr > scan + slen - 32 || sel_exit < hook_addr + 32 ||
        sel_exit > scan + slen - 32 || miss_exit < sel_exit + 32) return 0;

    // Both exits pass the same chart request arguments. A different target
    // or selected-position slot means this bridge cannot replay the call.
    const uint8_t *sel = (const uint8_t *)sel_exit;
    if (memcmp(sel, "\x45\x8b\xc2\x48\x8d\x94\x24", 7) ||
        fa_read_u32(sel + 7) != sel_slot || memcmp(sel + 11, "\x49\x8b\xc9\xe8", 4) ||
        sel_exit + 19 + (int32_t)fa_read_u32(sel + 15) != req_addr) return 0;

    // Measure whole-instruction hook_len >= 14 at hook_addr (must have zero RIP-rel insns)
    size_t hlen = 0;
    while (hlen < 14U) {
        X86Insn ins;
        if (!x86_decode_insn((const uint8_t *)(hook_addr + hlen), 32U - hlen, &ins) || ins.len == 0) return 0;
        if (ins.is_rip_rel || ins.is_branch) return 0;
        hlen += ins.len;
    }
    if (hlen > sizeof(out->hook_orig)) return 0;

    // Measure whole-instruction sel_len >= 14 at selected_exit (for Mode 2)
    size_t sl = 0;
    while (sl < 14U && sel_exit + sl < scan + slen) {
        X86Insn ins;
        if (!x86_decode_insn((const uint8_t *)(sel_exit + sl), 32U - sl, &ins) || ins.len == 0) break;
        if (ins.is_rip_rel || ins.is_branch) break;
        sl += ins.len;
    }

    // Do not relocate any bytes another branch can enter midway.
    pos = 0;
    while (pos < slen) {
        X86Insn ins;
        if (!x86_decode_insn(sc + pos, slen - pos, &ins) || ins.len == 0) return 0;
        size_t next = pos + ins.len;
        if (ins.is_branch && ins.has_imm) {
            uintptr_t tgt = (uintptr_t)((intptr_t)(scan + next) + (intptr_t)ins.imm);
            if ((tgt > hook_addr && tgt < hook_addr + hlen) ||
                (tgt > sel_exit && tgt < sel_exit + sl) ||
                (tgt > miss_exit && tgt < miss_exit + 16)) return 0;
        }
        pos = next;
    }

    out->addr              = scan;
    out->func_len          = slen;
    out->hook_addr         = hook_addr;
    out->hook_len          = (uint32_t)hlen;
    out->resume_addr       = hook_addr + hlen;
    out->selected_exit     = sel_exit;
    out->missing_exit      = miss_exit;
    out->sel_len           = (uint32_t)sl;
    out->sel_resume        = sel_exit + sl;
    out->miss_len          = 16U;
    out->miss_resume       = miss_exit + 16U;
    out->radar_slot        = radar_slot;
    out->chart_slot        = chart_slot;
    out->radius_slot       = radius_slot;
    out->sel_slot          = sel_slot;
    out->miss_slot         = miss_slot;
    out->ent_surf_off      = ent_surf_off;
    out->surf_idx_off      = surf_idx_off;
    out->surf_mgs_off      = surf_mgs_off;
    out->mgs_w_off         = mgs_w_off;
    out->mgs_h_off         = mgs_h_off;
    out->chart_req_beg_off = chart_req_beg;
    out->chart_req_end_off = chart_req_end;
    out->chart_cols_off    = chart_cols;
    out->chart_xlo_off     = chart_xlo;
    out->chart_xhi_off     = chart_xhi;
    out->req_chunk_addr    = req_addr;
    memcpy(out->hook_orig, (const void *)hook_addr, hlen);
    if (sl >= 14U && sl <= sizeof(out->sel_orig)) {
        memcpy(out->sel_orig, (const void *)sel_exit, sl);
        memcpy(out->miss_orig, (const void *)miss_exit, 16U);
        out->diag_valid = 1;
    }
    out->valid = 1;
    return 1;
}
