// ============================================================================
// Util::mortonIndex BMI2 PDEP Replacement (FA_RADAR_OPT)
// Windows x64 port:
//   On Windows, Chart::beingProcessed is inlined while Util::mortonIndex(x, y)
//   is a standalone 146 B leaf function:
//     ECX = int32_t x, EDX = int32_t y  ->  RAX = uint64_t mortonKey
//   Modes:
//     1 = in-place 47 B zero-stack BMI2 PDEP stub (recommended)
//     2 = diagnostic rdtsc + exactness verifier via trampoline (FA_STATS=2)
//     3 = entry jmp to C BMI2 helper
// ============================================================================

typedef uint64_t (__cdecl *radar_morton_fn)(int32_t, int32_t);
static radar_morton_fn orig_morton_index;

static uint64_t radar_stat_calls;
static uint64_t radar_stat_mismatch;
static uint64_t radar_stat_orig_cyc;
static uint64_t radar_stat_bmi2_cyc;

// Verified 47-byte Win64 BMI2 PDEP mortonIndex stub (zero stack, clobbers eax/ecx/edx/r8/rflags)
static const uint8_t fa_radar_inplace_stub[47] = {
    0x89, 0xc8,                                                 // mov eax, ecx
    0xc1, 0xf8, 0x1f,                                           // sar eax, 31
    0x8d, 0x0c, 0x09,                                           // lea ecx, [rcx + rcx]
    0x31, 0xc1,                                                 // xor ecx, eax
    0x89, 0xd0,                                                 // mov eax, edx
    0xc1, 0xf8, 0x1f,                                           // sar eax, 31
    0x8d, 0x14, 0x12,                                           // lea edx, [rdx + rdx]
    0x31, 0xc2,                                                 // xor edx, eax
    0x49, 0xb8, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, // movabs r8, 0x5555555555555555
    0xc4, 0xc2, 0xf3, 0xf5, 0xc0,                               // pdep rax, rcx, r8
    0x4d, 0x01, 0xc0,                                           // add r8, r8
    0xc4, 0xc2, 0xeb, 0xf5, 0xd0,                               // pdep rdx, rdx, r8
    0x48, 0x09, 0xd0,                                           // or rax, rdx
    0xc3                                                        // ret
};

static inline uint32_t fa_radar_zigzag(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (u << 1) ^ (0u - (u >> 31));
}

FA_BMI2_FN
static uint64_t __cdecl fa_morton_index_bmi2(int32_t x, int32_t y) {
    return _pdep_u64((uint64_t)fa_radar_zigzag(x), 0x5555555555555555ULL) |
           _pdep_u64((uint64_t)fa_radar_zigzag(y), 0xaaaaaaaaaaaaaaaaULL);
}

FA_BMI2_FN
static uint64_t __cdecl fa_morton_index_diag(int32_t x, int32_t y) {
    uint64_t t0 = fa_rdtsc();
    uint64_t orig = orig_morton_index(x, y);
    uint64_t t1 = fa_rdtsc();
    uint64_t fast = fa_morton_index_bmi2(x, y);
    uint64_t t2 = fa_rdtsc();

    fa_simd_atomic_fetch_add_u64_relaxed(&radar_stat_calls, 1ULL);
    if (fast != orig) fa_simd_atomic_fetch_add_u64_relaxed(&radar_stat_mismatch, 1ULL);
    fa_simd_atomic_fetch_add_u64_relaxed(&radar_stat_orig_cyc, t1 - t0);
    fa_simd_atomic_fetch_add_u64_relaxed(&radar_stat_bmi2_cyc, t2 - t1);
    return orig;
}

// The native function branches too early for a trampoline, so copy all of it. Its
// branches stay inside, and the address of its table is relative to the code
static void *radar_copy_native(uintptr_t addr, size_t len) {
    uint8_t *page = len && len <= 4096 ? fa_alloc_exec_page(addr, 4096) : NULL;
    if (!page) return NULL;
    memcpy(page, (const void *)addr, len);
    for (size_t pos = 0, next; pos < len; pos = next) {
        X86Insn ins;
        if (!x86_decode_insn((const uint8_t *)addr + pos, len - pos, &ins) || !ins.len) goto fail;
        next = pos + ins.len;
        if (ins.is_branch && !ins.is_ret && (!ins.has_imm || (int64_t)next + ins.imm < 0 || (int64_t)next + ins.imm >= (int64_t)len)) goto fail;
        if (!ins.is_rip_rel) continue;
        int64_t disp = (int64_t)addr - (int64_t)(uintptr_t)page + ins.disp;
        if (ins.has_imm || disp < INT32_MIN || disp > INT32_MAX) goto fail;
        int32_t rel = (int32_t)disp;
        memcpy(page + next - 4, &rel, 4);
    }
    if (fa_seal_code(page, 4096)) return page;
fail:
    VirtualFree(page, 0, MEM_RELEASE);
    return NULL;
}

static void fa_radar_format_stats(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!radar_opt_active) { buf[0] = '\0'; return; }
    uint64_t calls = fa_simd_atomic_load_u64_relaxed(&radar_stat_calls);
    uint64_t mism  = fa_simd_atomic_load_u64_relaxed(&radar_stat_mismatch);
    uint64_t ocyc  = fa_simd_atomic_load_u64_relaxed(&radar_stat_orig_cyc);
    uint64_t bcyc  = fa_simd_atomic_load_u64_relaxed(&radar_stat_bmi2_cyc);
    double avg_o = calls ? (double)ocyc / (double)calls : 0.0;
    double avg_b = calls ? (double)bcyc / (double)calls : 0.0;
    snprintf(buf, cap,
             "[FA-WIN] radar: calls=%" PRIu64 " mismatch=%" PRIu64 " orig_cyc=%.1f bmi2_cyc=%.1f\n",
             calls, mism, avg_o, avg_b);
}

static void install_radar_detour(void) {
    if (cfg_radar_opt <= 0 || radar_opt_active) return;
    if (!fa_has_bmi2()) {
        static const char msg[] = "[FA-WIN] warn: FA_RADAR_OPT requires BMI2 CPU support\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }
    if (!exe_func_count || !discover_radar(&fa_radar) || !fa_radar.valid) {
        static const char msg[] = "[FA-WIN] warn: FA_RADAR_OPT has no effect, Util::mortonIndex not supported\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
        return;
    }
    if (cfg_radar_opt == 1) {
        FaPatch patch = {fa_radar.addr, {0}, sizeof(fa_radar_inplace_stub), 0};
        memcpy(patch.bytes, fa_radar_inplace_stub, patch.size);
        if (fa_radar.func_len >= patch.size && fa_apply_patches(&patch, 1)) {
            radar_opt_active = 1;
        }
    } else if (cfg_radar_opt == 2) {
        orig_morton_index = (radar_morton_fn)radar_copy_native(fa_radar.addr, fa_radar.func_len);
        if (orig_morton_index && fa_patch_entry_jmp(fa_radar.addr, (void *)(uintptr_t)fa_morton_index_diag)) {
            radar_opt_active = 1;
        } else if (orig_morton_index) {
            VirtualFree((void *)(uintptr_t)orig_morton_index, 0, MEM_RELEASE);
            orig_morton_index = NULL;
        }
    } else if (cfg_radar_opt == 3) {
        if (fa_patch_entry_jmp(fa_radar.addr, (void *)(uintptr_t)fa_morton_index_bmi2)) {
            radar_opt_active = 1;
        }
    }
    if (!radar_opt_active) {
        static const char msg[] = "[FA-WIN] warn: FA_RADAR_OPT could not be installed\n";
        write_stderr_raw(msg, sizeof(msg) - 1);
    }
}
