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
