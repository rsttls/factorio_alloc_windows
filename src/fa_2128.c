// The additional fast paths depend on MSVC layouts and control flow. Check
// the complete, relocation-free .text of the supplied Win64 2.1.28 image
// before installing any code patches. RVAs below are relative to the ASLR
// base. The older RTTI/decoder-based features remain independent.
enum {
    FA_2128_NONE       = 0,
    FA_2128_STANDALONE = 1,
    FA_2128_STEAM      = 2
};

static int fa_2128;

static const uint8_t *fa_item_index(void) {
    // PrototypeList<ItemPrototype>::indexToPrototype
    return (const uint8_t *)(exe_base + (fa_2128 == FA_2128_STEAM ? 0x2a439a0 : 0x2a4b8e0));
}

FA_INLINE uint16_t fa_read_u16(const uint8_t *p) {
    uint16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static int fa_match_2128(void) {
    static const struct {
        int      id;
        uint32_t image_size;
        size_t   text_len;
        uint64_t text_hash;
    } builds[] = {
        { FA_2128_STANDALONE, 0x31e6000U, 0x1ff65e4U, UINT64_C(0x60597b7bae8afb35) },
        { FA_2128_STEAM,      0x31e0000U, 0x1ff0d14U, UINT64_C(0x23afd099cfb27315) },
    };
    if (!exe_func_count) return FA_2128_NONE;
    for (size_t b = 0; b < sizeof(builds) / sizeof(builds[0]); ++b) {
        if (exe_image_size != builds[b].image_size ||
            !exe_text_range(exe_base + 0x1000, builds[b].text_len)) continue;
        const uint8_t *text = (const uint8_t *)(exe_base + 0x1000);
        uint64_t hash = UINT64_C(14695981039346656037);
        for (size_t i = 0; i < builds[b].text_len; ++i)
            hash = (hash ^ text[i]) * UINT64_C(1099511628211);
        if (hash == builds[b].text_hash) return builds[b].id;
    }
    return FA_2128_NONE;
}

// All three sites are inside call-making Win64 frames with aligned RSP,
// available 32-byte home space, dead flags and no live volatile registers.
// Replay only whole, straight-line, position-independent instructions. The
// extra jump, when present, bypasses the native calculation on success.
static uint8_t *fa_inside_bridge(uintptr_t site, size_t span,
                                 const uint8_t *args, size_t nargs, uintptr_t fn,
                                 const uint8_t *result, size_t nresult, uintptr_t success) {
    if (!fa_2128 || span < 14 || span > 48 || nargs > 64 || nresult > 64 ||
        !exe_text_range(site, span) || (success && !pc_in_exe_text(success))) return NULL;
    uint8_t *page = fa_alloc_exec_page(site, 4096);
    if (!page) return NULL;
    uint8_t *p = page;
    memcpy(p, args, nargs);
    p += nargs;
    *p++ = 0x48; *p++ = 0xb8; // mov rax, fn
    memcpy(p, &fn, 8);
    p += 8;
    *p++ = 0xff; *p++ = 0xd0; // call rax
    if (success) {
        *p++ = 0x85; *p++ = 0xc0; // test eax, eax
        *p++ = 0x74; *p++ = (uint8_t)(nresult + 14);
    }
    if (nresult) memcpy(p, result, nresult);
    p += nresult;
    if (success) {
        FaPatch done = fa_jump_patch((uintptr_t)p, success);
        memcpy(p, done.bytes, done.size);
        p += done.size;
    }
    memcpy(p, (const void *)site, span);
    p += span;
    FaPatch back = fa_jump_patch((uintptr_t)p, site + span);
    memcpy(p, back.bytes, back.size);
    if (fa_seal_code(page, 4096)) return page;
    VirtualFree(page, 0, MEM_RELEASE);
    return NULL;
}

// The two fingerprinted images have identical instruction boundaries at
// these sites. Spans were checked against the PDB functions and disassembly.
// branch is the one-based offset of a relative jump, zero for linear code.
typedef struct {
    uint32_t standalone, steam;
    uint8_t span, branch;
} FaMarkSite;

static int fa_mark_sites(const FaMarkSite *sites, size_t count, volatile int32_t *dirty) {
    enum { stride = 80 };
    FaPatch patches[256];
    if (!fa_2128 || !count || count > 256) return 0;
    uint8_t *page = fa_alloc_exec_page(exe_base, count * stride);
    if (!page) return 0;
    for (size_t i = 0; i < count; ++i) {
        const FaMarkSite *site = sites + i;
        uintptr_t pc = exe_base + (fa_2128 == FA_2128_STEAM ? site->steam : site->standalone);
        const uint8_t *src = (const uint8_t *)pc;
        uint8_t *p = page + i * stride;
        intptr_t delta = (intptr_t)p - (intptr_t)(pc + 5);
        if (delta < INT32_MIN || delta > INT32_MAX || site->span < 5 ||
            site->span > 16 || !exe_text_range(pc, site->span)) goto fail;
        int32_t rel = (int32_t)delta;
        FaPatch patch = {pc, {0xe9}, 5, 0};
        memcpy(patch.bytes + 1, &rel, 4);
        patches[i] = patch;

        // Preserve flags and R11. All readers consume the aligned flag
        // with an interlocked exchange before consulting cached state.
        memcpy(p, "\x41\x53\x49\xbb", 4);
        memcpy(p + 4, &dirty, 8);
        memcpy(p + 12, "\x41\xc7\x03\x01\0\0\0\x41\x5b", 9);
        p += 21;
        unsigned copied = 0;
        if (site->branch) {
            unsigned off = site->branch - 1;
            if (off >= site->span) goto fail;
            memcpy(p, src, off);
            p += off;
            const uint8_t *j = src + off;
            unsigned len;
            int32_t disp;
            if (j[0] == 0xe9) {
                len = 5;
                memcpy(&disp, j + 1, 4);
            } else if ((j[0] & 0xf0) == 0x70 || (j[0] == 0x0f && (j[1] & 0xf0) == 0x80)) {
                // Invert the condition and skip over the absolute taken jump.
                len = j[0] == 0x0f ? 6 : 2;
                if (len == 6) memcpy(&disp, j + 2, 4);
                else disp = (int8_t)j[1];
                *p++ = (uint8_t)(0x70 | ((j[len == 6 ? 1 : 0] ^ 1) & 15));
                *p++ = 14;
            } else goto fail;
            copied = off + len;
            uintptr_t target = pc + copied + disp;
            if (copied > site->span || target - pc < site->span || !pc_in_exe_text(target)) goto fail;
            FaPatch taken = fa_jump_patch((uintptr_t)p, target);
            memcpy(p, taken.bytes, 14);
            p += 14;
        }
        memcpy(p, src + copied, site->span - copied);
        p += site->span - copied;
        FaPatch back = fa_jump_patch((uintptr_t)p, pc + site->span);
        memcpy(p, back.bytes, 14);
    }
    if (fa_seal_code(page, count * stride) && fa_apply_patches(patches, count)) return 1;
fail:
    VirtualFree(page, 0, MEM_RELEASE);
    return 0;
}
