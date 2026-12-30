// The additional fast paths depend on MSVC layouts and control flow. Check
// the complete, relocation-free .text of the supplied Win64 2.1.28 image
// before installing any code patches. RVAs below are relative to the ASLR
// base. The older RTTI/decoder-based features remain independent.
static int fa_2128;

static int fa_match_2128(void) {
    if (!exe_func_count || exe_image_size != 0x31e6000 ||
        !exe_text_range(exe_base + 0x1000, 0x1ff65e4)) return 0;
    const uint8_t *text = (const uint8_t *)(exe_base + 0x1000);
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < 0x1ff65e4; ++i)
        hash = (hash ^ text[i]) * UINT64_C(1099511628211);
    return hash == UINT64_C(0x60597b7bae8afb35);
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
