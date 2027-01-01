// Win64 Inserter::transferFromInventoryWithoutSpoilPriority. The native
// transfer still handles filters, item-specific equality and all mutations.
enum { ISK_HAND = 0x154, ISK_STEP = 24, ISK_KEY = 4, ISK_DATA = 8 };
typedef struct { int64_t left; const uint8_t *last; } FaIskPos;

static int cfg_ins_stacks, ins_stacks_active;
static struct { uint64_t scans, stacks, checks, mism; } isk_stats;

FA_INLINE uint32_t isk_key(const uint8_t *stack) {
    uint32_t v;
    memcpy(&v, stack + ISK_KEY, sizeof(v));
    return v & 0xffffffU; // item in the low half, then quality
}
FA_INLINE uint64_t isk_data(const uint8_t *stack) {
    uint64_t v;
    memcpy(&v, stack + ISK_DATA, sizeof(v));
    return v;
}

// stack is the next one to look at and left the negative size of the stacks from
// there to the first one. last is the last stack taken up, or NULL
static FaIskPos isk_skip(const uint8_t *stack, int64_t left, const uint8_t *last, const uint8_t *inserter) {
    const uint32_t hand = isk_key(inserter + ISK_HAND - ISK_KEY);
    const int64_t start = left;
    while (left) {
        const uint32_t key = isk_key(stack);
        uint32_t same = 0;
        if (key & 0xffffU) {
            if (last && isk_key(last) == key) {
                if (isk_data(last) | isk_data(stack)) break; // the items decide
                same = key;
            } else if ((hand & 0xffffU) && key != hand) {
                last = stack;
                if (isk_data(stack)) goto one;
                same = key;
            } else {
                break;
            }
        }
        while (left <= -5 * ISK_STEP) {
            const uint8_t *s = stack - ISK_STEP;
            uint32_t a = isk_key(s), b = isk_key(s - ISK_STEP), c = isk_key(s - 2 * ISK_STEP), d = isk_key(s - 3 * ISK_STEP);
            if (left <= -480) fa_prefetch_t0(stack - 448);
            if (same) {
                if (((a ^ same) | (b ^ same) | (c ^ same) | (d ^ same)) ||
                    (isk_data(s) | isk_data(s - ISK_STEP) | isk_data(s - 2 * ISK_STEP) | isk_data(s - 3 * ISK_STEP))) break;
            } else if ((a | b | c | d) & 0xffffU) {
                break;
            }
            stack -= 4 * ISK_STEP;
            left += 4 * ISK_STEP;
        }
    one:
        left += ISK_STEP;
        if (left) stack -= ISK_STEP;
    }
    isk_stats.scans++;
    isk_stats.stacks += (unsigned long)(left - start) / ISK_STEP;
    return (FaIskPos){ left, last };
}

// Shadow: the stacks which the native loop has to pass after a search. next is the end
// of the next one it looks at, stop where the search ended, last the stack taken up there
static struct { const uint8_t *begin, *inserter, *next, *stop, *last; } isk_expect;

static void isk_shadow(const uint8_t *end, const uint8_t *begin, const uint8_t *last, const uint8_t *inserter) {
    if (isk_expect.next > isk_expect.begin) { // still on the way
        int same = begin == isk_expect.begin && inserter == isk_expect.inserter && end == isk_expect.next;
        if (same && end > isk_expect.stop) {
            isk_expect.next -= ISK_STEP;
            if (isk_expect.next == begin) isk_stats.checks++;
            return;
        }
        isk_expect.next = isk_expect.begin;
        isk_stats.checks++;
        if (same && last == isk_expect.last) return;
        isk_stats.mism++; // took up a stack on the way, or came to the end with another one
    }
    FaIskPos pos = isk_skip(end - ISK_STEP, begin - end, last, inserter);
    if (begin - pos.left < end) {
        isk_expect.begin    = begin;
        isk_expect.inserter = inserter;
        isk_expect.next     = end - ISK_STEP;
        isk_expect.stop     = begin - pos.left;
        isk_expect.last     = pos.last;
    }
}

// RBX points one past the next candidate, RDI to the start, RBP to
// the last stack. Only change RBP when the skipped run actually consumed it.
static const uint8_t *isk_search(const uint8_t *end, const uint8_t *begin,
                                 const uint8_t **last, const uint8_t *inserter) {
    if (cfg_ins_stacks == 2) {
        isk_shadow(end, begin, *last, inserter);
        return end;
    }
    FaIskPos pos = isk_skip(end - ISK_STEP, begin - end, *last, inserter);
    *last = pos.last;
    return begin - pos.left;
}

static int ins_stacks_install(void) {
    uintptr_t fn = exe_base + (fa_2128 == FA_2128_STEAM ? 0x48e3c0 : 0x492eb0);
    uint8_t *page = fa_alloc_exec_page(fn, 4096);
    if (!page) return 0;
    FaPatch patch = {fn + 0x60, {0xe9}, 5, 0};
    intptr_t rel = (intptr_t)page - (intptr_t)(patch.addr + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) goto fail;
    int32_t disp = (int32_t)rel;
    memcpy(patch.bytes + 1, &disp, 4);
    // Home space and scratch belong to the native outgoing call frame.
    static const uint8_t args[] = {
        0x48,0x89,0x6c,0x24,0x30,     // [rsp+30] = rbp
        0x48,0x89,0xd9, 0x48,0x89,0xfa, // rcx = rbx, rdx = rdi
        0x4c,0x8d,0x44,0x24,0x30,     // r8 = &last
        0x4d,0x89,0xf1, 0x48,0xb8     // r9 = r14, movabs rax, ...
    };
    static const uint8_t result[] = {
        0xff,0xd0, 0x48,0x8b,0x6c,0x24,0x30, // call rax, restore last
        0x48,0x89,0xc3, 0x48,0x8d,0x73,0xec, // rbx = end, rsi = end - 20
        0x48,0x39,0xfb, 0x75,0x0e            // skip exit when nonempty
    };
    uintptr_t search = (uintptr_t)isk_search;
    memcpy(page, args, sizeof(args));
    memcpy(page + sizeof(args), &search, 8);
    memcpy(page + sizeof(args) + 8, result, sizeof(result));
    uint8_t *p = page + sizeof(args) + 8 + sizeof(result);
    FaPatch done = fa_jump_patch((uintptr_t)p, fn + 0x180);
    memcpy(p, done.bytes, 14);
    p += 14;
    memcpy(p, (const void *)patch.addr, 6); // movzx eax,[rsi] / test ax,ax
    FaPatch back = fa_jump_patch((uintptr_t)p + 6, fn + 0x66);
    memcpy(p + 6, back.bytes, 14);
    if (fa_seal_code(page, 4096) && fa_apply_patches(&patch, 1)) return 1;
fail:
    VirtualFree(page, 0, MEM_RELEASE);
    return 0;
}
