// ============================================================================
// Portable Windows x64 Call-Site Unwrapper (.pdata UNWIND_INFO + Epilogue)
// ============================================================================
// On Windows x64, MSVC statically links _malloc_base / malloc / operator new
// into factorio.exe and omits frame pointers, using .pdata UNWIND_INFO instead.
// We decode each wrapper's exact stack frame delta ONCE via RtlLookupFunctionEntry
// and cache (pc -> delta_qwords) in wrap_cache for ~3 ns steady-state unwrapping.

typedef union {
    struct {
        uint8_t CodeOffset;
        uint8_t UnwindOp : 4;
        uint8_t OpInfo   : 4;
    } s;
    uint16_t FrameOffset;
} FA_UNWIND_CODE;

typedef struct {
    uint8_t Version       : 3;
    uint8_t Flags         : 5;
    uint8_t SizeOfProlog;
    uint8_t CountOfCodes;
    uint8_t FrameRegister : 4;
    uint8_t FrameOffset   : 4;
    FA_UNWIND_CODE UnwindCode[1];
} FA_UNWIND_INFO;

FA_STATIC_ASSERT(sizeof(FA_UNWIND_CODE) == 2, unwind_code_2b);
FA_STATIC_ASSERT(offsetof(FA_UNWIND_INFO, UnwindCode) == 4, unwind_info_hdr_4b);

#define FA_UWOP_PUSH_NONVOL     0
#define FA_UWOP_ALLOC_LARGE     1
#define FA_UWOP_ALLOC_SMALL     2
#define FA_UWOP_SET_FPREG       3
#define FA_UWOP_SAVE_NONVOL     4
#define FA_UWOP_SAVE_NONVOL_FAR 5
#define FA_UWOP_EPILOG          6
#define FA_UWOP_SPARE_CODE      7
#define FA_UWOP_SAVE_XMM128     8
#define FA_UWOP_SAVE_XMM128_FAR 9
#define FA_UWOP_PUSH_MACHFRAME  10
#define FA_UNW_FLAG_CHAININFO   0x04

FA_INLINE int exe_text_range(uintptr_t pc, size_t size) {
    for (int i = 0; i < exe_x_count; i++) {
        if (pc >= exe_x_start[i] && pc < exe_x_end[i] && size <= exe_x_end[i] - pc) {
            return 1;
        }
    }
    return 0;
}

FA_INLINE int pc_in_exe_text(uintptr_t pc) {
    return exe_text_range(pc, 3);
}

static int32_t pdata_frame_qwords(uintptr_t pc, uint32_t *out_func_size,
                                  uint32_t *out_func_off, uint32_t *out_func_rem,
                                  int *out_has_rf) {
    if (out_has_rf) *out_has_rf = 0;
    DWORD64 img_base = 0;
    const RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry((DWORD64)pc, &img_base, NULL);
    if (!rf || (DWORD64)pc < img_base + rf->BeginAddress || (DWORD64)pc >= img_base + rf->EndAddress) {
        return 0;
    }
    if (out_has_rf) *out_has_rf = 1;
    uint32_t rva = (uint32_t)((DWORD64)pc - img_base);
    if (out_func_size) *out_func_size = rf->EndAddress - rf->BeginAddress;
    if (out_func_off)  *out_func_off  = rva - rf->BeginAddress;
    if (out_func_rem)  *out_func_rem  = rf->EndAddress - rva;

    int64_t total_bytes = 0;

    for (int chain = 0; chain < 6 && rf; chain++) {
        // Handle PGO/hot-cold chained RUNTIME_FUNCTION indirection (UnwindData bit 0 == 1)
        if (rf->UnwindData & 1U) {
            rf = (const RUNTIME_FUNCTION *)(uintptr_t)(img_base + (rf->UnwindData & ~1U));
            continue;
        }
        const FA_UNWIND_INFO *ui = (const FA_UNWIND_INFO *)(uintptr_t)(img_base + rf->UnwindData);
        if (!ui || ui->Version == 0 || ui->Version > 2) return 0;
        // Skip dynamic-frame / alloca functions using a frame register
        if (ui->FrameRegister != 0) return 0;
        if (rva >= rf->BeginAddress && rva < rf->EndAddress &&
            rva < rf->BeginAddress + ui->SizeOfProlog) {
            return 0;
        }

        uint32_t i = 0;
        while (i < ui->CountOfCodes) {
            uint8_t op   = ui->UnwindCode[i].s.UnwindOp;
            uint8_t info = ui->UnwindCode[i].s.OpInfo;
            switch (op) {
                case FA_UWOP_PUSH_NONVOL:
                    total_bytes += 8;
                    i += 1;
                    break;
                case FA_UWOP_ALLOC_SMALL:
                    total_bytes += (int64_t)info * 8 + 8;
                    i += 1;
                    break;
                case FA_UWOP_ALLOC_LARGE:
                    if (info == 0) {
                        if (i + 1 >= ui->CountOfCodes) return 0;
                        total_bytes += (int64_t)ui->UnwindCode[i + 1].FrameOffset * 8;
                        i += 2;
                    } else {
                        if (i + 2 >= ui->CountOfCodes) return 0;
                        uint32_t sz = (uint32_t)ui->UnwindCode[i + 1].FrameOffset |
                                      ((uint32_t)ui->UnwindCode[i + 2].FrameOffset << 16);
                        total_bytes += (int64_t)sz;
                        i += 3;
                    }
                    break;
                case FA_UWOP_SET_FPREG:
                case FA_UWOP_SPARE_CODE:
                    return 0;
                case FA_UWOP_SAVE_NONVOL:
                case FA_UWOP_SAVE_XMM128:
                    i += 2;
                    break;
                case FA_UWOP_SAVE_NONVOL_FAR:
                case FA_UWOP_SAVE_XMM128_FAR:
                    i += 3;
                    break;
                case FA_UWOP_EPILOG:
                    if (ui->Version < 2 || i + 1 >= ui->CountOfCodes) return 0;
                    i += 2;
                    break;
                case FA_UWOP_PUSH_MACHFRAME:
                    total_bytes += (info ? 48 : 40);
                    i += 1;
                    break;
                default:
                    return 0;
            }
        }
        if (ui->Flags & FA_UNW_FLAG_CHAININFO) {
            uint32_t aligned_codes = (ui->CountOfCodes + 1U) & ~1U;
            rf = (const RUNTIME_FUNCTION *)&ui->UnwindCode[aligned_codes];
        } else {
            break;
        }
    }

    if (total_bytes <= 0 || (total_bytes & 7) != 0 || total_bytes > 160) return 0;
    // qwords to advance from current return-address slot to caller's return-address slot:
    // 1 (this return address) + (total_bytes / 8)
    int32_t qwords = 1 + (int32_t)(total_bytes >> 3);
    // Win64 ABI keeps RSP 16B-aligned before CALL, so (1 + frame_qwords) is always even >= 2
    return (qwords >= 2 && (qwords & 1) == 0 && qwords <= 22) ? qwords : 0;
}

// Inspects the return-site instruction stream to distinguish MSVC/Clang/GCC
// allocator wrappers (operator new, malloc, _malloc_base, _calloc_base) from real callers.
static int looks_like_wrapper_site(uintptr_t pc, uint32_t func_size,
                                   uint32_t func_off, uint32_t func_rem, int is_heap_direct) {
    if (func_size == 0 || func_size > 384U) return 0;
    // Direct caller of HeapAlloc inside factorio.exe (e.g. MSVC _malloc_base / _calloc_base)
    if (is_heap_direct && func_size <= 320U) return 1;

    const uint8_t *ins = (const uint8_t *)pc;
    // Must follow `call rel32` (e8), `call [rip+disp32]` (ff 15), or `call reg` (ff d0..d7 / 41 ff d0..d7)
    int after_call = (func_off >= 5U && ins[-5] == 0xe8) ||
                     (func_off >= 6U && ins[-6] == 0xff && ins[-5] == 0x15) ||
                     (func_off >= 2U && ins[-2] == 0xff && (ins[-1] >= 0xd0 && ins[-1] <= 0xd7));
    if (!after_call) return 0;

    // Pattern 1: `test rax, rax` (48 85 c0) followed by je/jne (standard operator new / malloc NULL check)
    if (func_rem >= 5U && ins[0] == 0x48 && ins[1] == 0x85 && ins[2] == 0xc0 &&
        (ins[3] == 0x74 || ins[3] == 0x75 ||
         (ins[3] == 0x0f && (ins[4] == 0x84 || ins[4] == 0x85)))) {
        return (func_size <= 256U);
    }

    // Pattern 2: immediate epilogue (`add rsp, imm8` / `mov r64, [rsp+imm8]` / `pop r64` -> `ret`).
    // The block stays in rax, code that overwrites rax does not return it.
    // _realloc_base jumps to its epilogue after it called _malloc_base.
    const uint8_t *ep  = ins;
    const uint8_t *end = ins + func_rem;
    if (func_rem >= 2U && ep[0] == 0xeb && ep[1] < 0x80) ep += 2 + ep[1]; // jmp rel8
    for (int steps = 0; steps < 8 && ep < end; steps++) {
        if (ep[0] == 0xc3) return 1;
        if (ep + 4 <= end && ep[0] == 0x48 && ep[1] == 0x83 && ep[2] == 0xc4) { // add rsp, imm8
            ep += 4;
        } else if (ep + 5 <= end && (ep[0] == 0x48 || ep[0] == 0x4c) && ep[1] == 0x8b &&
                   (ep[2] & 0xc7) == 0x44 && ep[3] == 0x24 &&
                   (ep[0] != 0x48 || ep[2] != 0x44)) { // mov r64, [rsp + disp8] (MSVC shadow restore)
            ep += 5;
        } else if (ep[0] >= 0x59 && ep[0] <= 0x5f && ep[0] != 0x5c) { // pop r64
            ep += 1;
        } else if (ep + 2 <= end && ep[0] == 0x41 && ep[1] >= 0x58 && ep[1] <= 0x5f) { // pop r8..r15
            ep += 2;
        } else {
            break;
        }
    }
    return 0;
}

FA_INLINE int32_t lookup_wrapper_delta(uintptr_t pc, int is_heap_direct) {
    if (pc < 0x10000ULL) return 0;
    if (!is_heap_direct && pc_in_exe_text(pc)) {
        const uint8_t *ins = (const uint8_t *)pc;
        uint8_t b0 = ins[0];
        if (b0 != 0x48 && b0 != 0x4c && b0 != 0x41 && b0 != 0xc3 && b0 != 0xeb && (b0 < 0x59 || b0 > 0x5f)) {
            return 0;
        }
        if (b0 == 0x48) {
            if (!((ins[1] == 0x85 && ins[2] == 0xc0) ||
                  (ins[1] == 0x83 && ins[2] == 0xc4) ||
                  (ins[1] == 0x8b && (ins[2] & 0xc7) == 0x44 && ins[2] != 0x44))) {
                return 0;
            }
        } else if (b0 == 0x4c) {
            if (!(ins[1] == 0x8b && (ins[2] & 0xc7) == 0x44)) return 0;
        } else if (b0 == 0x41) {
            if (ins[1] < 0x58 || ins[1] > 0x5f) return 0;
        }
    }

    uint64_t pc48 = (uint64_t)pc & 0x0000FFFFFFFFFFFFULL;
    // Include is_heap_direct bit in lookup hash/tag so HeapAlloc direct frames cache separately
    uint64_t tag  = pc48 | ((uint64_t)(is_heap_direct ? 1U : 0U) << 56);
    uint64_t h    = hash64(tag);
    uint32_t base = (uint32_t)(h & (WRAP_CACHE_SIZE - 4U));
    for (uint32_t w = 0; w < 4U; w++) {
        uint64_t entry = fa_atomic_load_u64(&wrap_cache[base + w]);
        if (FA_LIKELY((entry & 0x0100FFFFFFFFFFFFULL) == tag && (entry >> 63) != 0)) {
            return (int32_t)((entry >> 48) & 0xFFU);
        }
        if (entry == 0) break;
    }

    if (FA_UNLIKELY(FA_STATS_ANY)) {
        fa_atomic_fetch_add_u32(&stat_wrap_misses, 1U);
    }
    int32_t d = 0;
    uint32_t fsz = 0, foff = 0, frem = 0;
    int has_rf = 0;
    int32_t q = pdata_frame_qwords(pc, &fsz, &foff, &frem, &has_rf);
    if (!has_rf) return 0;
    if (q > 0 && looks_like_wrapper_site(pc, fsz, foff, frem, is_heap_direct)) {
        d = q;
    }
    uint64_t packed = (1ULL << 63) | ((uint64_t)(is_heap_direct ? 1U : 0U) << 56) |
                      ((uint64_t)(uint32_t)(d & 0xFF) << 48) | pc48;
    uint32_t victim = base + (uint32_t)((h >> 16) & 3U);
    int placed = 0;
    for (uint32_t w = 0; w < 4U; w++) {
        uint64_t entry = fa_atomic_load_u64(&wrap_cache[base + w]);
        if (entry == 0 || (entry & 0x0100FFFFFFFFFFFFULL) == tag) {
            victim = base + w;
            placed = 1;
            break;
        }
    }
    if (!placed) {
        uint32_t rot = (uint32_t)((h >> 16) & 3U);
        for (uint32_t w = 0; w < 4U; w++) {
            uint32_t slot = base + ((rot + w) & 3U);
            uint64_t entry = fa_atomic_load_u64(&wrap_cache[slot]);
            if (((entry >> 48) & 0xFFU) == 0) {
                victim = slot;
                break;
            }
        }
    }
    fa_atomic_store_u64(&wrap_cache[victim], packed);
    return d;
}

FA_INLINE void fa_get_stack_bounds(ULONG_PTR *out_lo, ULONG_PTR *out_hi) {
#ifdef _MSC_VER
    const NT_TIB *tib = (const NT_TIB *)NtCurrentTeb();
    *out_lo = (ULONG_PTR)tib->StackLimit;
    *out_hi = (ULONG_PTR)tib->StackBase;
#else
    ULONG_PTR hi, lo;
    __asm__("movq %%gs:8, %0\n\tmovq %%gs:16, %1" : "=r"(hi), "=r"(lo));
    *out_lo = lo;
    *out_hi = hi;
#endif
}

FA_INLINE uintptr_t resolve_caller_slot(uintptr_t *ret_slot, int is_heap_direct) {
    uintptr_t pc = *ret_slot;
    if (!cfg_unwrap) return pc;

    // Inline 2-instruction TEB stack-bounds read (gs:[0x08]=StackBase, gs:[0x10]=StackLimit)
    ULONG_PTR stack_lo, stack_hi;
    fa_get_stack_bounds(&stack_lo, &stack_hi);

    uintptr_t *cur = ret_slot;
    for (int depth = 0; depth < 4; depth++) {
        int32_t d = lookup_wrapper_delta(pc, (depth == 0) ? is_heap_direct : 0);
        if (d <= 0) break;
        uintptr_t *next = cur + d;
        if ((ULONG_PTR)next < stack_lo || (ULONG_PTR)(next + 1) > stack_hi) break;
        uintptr_t npc = *next;
        if (npc < 0x10000ULL) break;
        cur = next;
        pc  = npc;
    }
    return pc;
}

#if defined(_MSC_VER)
  #define FA_HAS_ADDR_OF_RET 1
#elif defined(__has_builtin)
  #if __has_builtin(_AddressOfReturnAddress)
    #define FA_HAS_ADDR_OF_RET 1
  #endif
#endif

#if (defined(__clang__) && !defined(FA_HAS_ADDR_OF_RET)) || defined(FA_TESTING)
static int fa_parse_self_unwind_info(DWORD64 img_base, const RUNTIME_FUNCTION *rf,
                                     int *out_use_bp, int64_t *out_bytes) {
    int use_bp = 0;
    int64_t bytes = 0;
    for (int chain = 0; chain < 6 && rf; chain++) {
        if (rf->UnwindData & 1U) {
            rf = (const RUNTIME_FUNCTION *)(uintptr_t)(img_base + (rf->UnwindData & ~1U));
            continue;
        }
        const FA_UNWIND_INFO *ui = (const FA_UNWIND_INFO *)(uintptr_t)(img_base + rf->UnwindData);
        if (!ui || ui->Version == 0 || ui->Version > 2) return 0;

        uint32_t i = 0;
        while (i < ui->CountOfCodes) {
            uint8_t op   = ui->UnwindCode[i].s.UnwindOp;
            uint8_t info = ui->UnwindCode[i].s.OpInfo;
            switch (op) {
                case FA_UWOP_PUSH_NONVOL:
                    bytes += 8;
                    i += 1;
                    break;
                case FA_UWOP_ALLOC_SMALL:
                    bytes += (int64_t)info * 8 + 8;
                    i += 1;
                    break;
                case FA_UWOP_ALLOC_LARGE:
                    if (info == 0) {
                        if (i + 1 >= ui->CountOfCodes) return 0;
                        bytes += (int64_t)ui->UnwindCode[i + 1].FrameOffset * 8;
                        i += 2;
                    } else {
                        if (i + 2 >= ui->CountOfCodes) return 0;
                        uint32_t sz = (uint32_t)ui->UnwindCode[i + 1].FrameOffset |
                                      ((uint32_t)ui->UnwindCode[i + 2].FrameOffset << 16);
                        bytes += (int64_t)sz;
                        i += 3;
                    }
                    break;
                case FA_UWOP_SET_FPREG:
                    if (ui->FrameRegister != 5) return 0;
                    use_bp = 1;
                    bytes = -((int64_t)ui->FrameOffset * 16);
                    i += 1;
                    break;
                case FA_UWOP_SAVE_NONVOL:
                case FA_UWOP_SAVE_XMM128:
                    i += 2;
                    break;
                case FA_UWOP_SAVE_NONVOL_FAR:
                case FA_UWOP_SAVE_XMM128_FAR:
                    i += 3;
                    break;
                case FA_UWOP_EPILOG:
                    if (ui->Version < 2 || i + 1 >= ui->CountOfCodes) return 0;
                    i += 2;
                    break;
                case FA_UWOP_PUSH_MACHFRAME:
                    bytes += (info ? 48 : 40);
                    i += 1;
                    break;
                default:
                    return 0;
            }
        }
        if (ui->Flags & FA_UNW_FLAG_CHAININFO) {
            uint32_t aligned_codes = (ui->CountOfCodes + 1U) & ~1U;
            rf = (const RUNTIME_FUNCTION *)&ui->UnwindCode[aligned_codes];
        } else {
            break;
        }
    }

    if (bytes < 0 || (bytes & 7) != 0 || bytes > 4096) return 0;
    *out_use_bp = use_bp;
    *out_bytes  = bytes;
    return 1;
}
#endif

#ifdef FA_HAS_ADDR_OF_RET
  #if defined(__clang__) && !defined(_MSC_VER)
    void *_AddressOfReturnAddress(void);
  #endif
  #define FA_RESOLVE_CALLER(is_heap) resolve_caller_slot((uintptr_t *)_AddressOfReturnAddress(), (is_heap))
#elif defined(__clang__)
  // On Win64, Clang sets RBP to RSP + FrameOffset and lowers __builtin_frame_address(0)
  // to RSP, placing the return address slot well above it. Decode our hook's own .pdata
  // UNWIND_INFO once per hook call site (exact Win64 RtlVirtualUnwind rules) and cache it.
  FA_WORKER_FN
  static int32_t fa_find_self_ret_offset(uintptr_t *sp, uintptr_t *bp, uintptr_t ret_pc) {
      uintptr_t self_pc = (uintptr_t)__builtin_return_address(0);
      DWORD64 img_base = 0;
      const RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry((DWORD64)self_pc, &img_base, NULL);
      if (!rf || (DWORD64)self_pc < img_base + rf->BeginAddress ||
          (DWORD64)self_pc >= img_base + rf->EndAddress) {
          return -1;
      }

      int use_bp = 0;
      int64_t bytes = 0;
      if (!fa_parse_self_unwind_info(img_base, rf, &use_bp, &bytes)) return -1;
      int32_t qwords = (int32_t)(bytes >> 3);
      uintptr_t *slot = (use_bp ? bp : sp) + qwords;
      ULONG_PTR stack_lo, stack_hi;
      fa_get_stack_bounds(&stack_lo, &stack_hi);
      if ((ULONG_PTR)slot < stack_lo || (ULONG_PTR)(slot + 1) > stack_hi) return -1;
      if (*slot != ret_pc) return -1;
      return ((qwords + 1) << 1) | (use_bp ? 1 : 0);
  }

  FA_INLINE uintptr_t resolve_caller_clang(uintptr_t pc, uintptr_t *sp, uintptr_t *bp,
                                           volatile int32_t *cache, int is_heap_direct) {
      if (!cfg_unwrap) return pc;
      int32_t enc = fa_atomic_load_i32_relaxed(cache);
      if (FA_UNLIKELY(enc <= 0)) {
          if (enc < 0) return pc;
          enc = fa_find_self_ret_offset(sp, bp, pc);
          fa_atomic_store_i32(cache, enc);
          if (enc <= 0) return pc;
      }
      uintptr_t *slot = ((enc & 1) ? bp : sp) + ((enc >> 1) - 1);
      if (FA_LIKELY(*slot == pc)) {
          return resolve_caller_slot(slot, is_heap_direct);
      }
      return pc;
  }

  #define FA_RESOLVE_CALLER(is_heap) __extension__ ({ \
      static volatile int32_t _fa_ret_off = 0; \
      uintptr_t *_fa_sp, *_fa_bp; \
      __asm__ volatile("movq %%rsp, %0\n\tmovq %%rbp, %1" : "=r"(_fa_sp), "=r"(_fa_bp)); \
      resolve_caller_clang((uintptr_t)__builtin_return_address(0), _fa_sp, _fa_bp, &_fa_ret_off, (is_heap)); \
  })
#else
  // On MinGW-w64 GCC, verify that the frame-pointer return slot matches __builtin_return_address(0)
  // (scanning up to 8 qwords above RBP in case Win64 SEH pushed callee-saved registers before RBP).
  FA_INLINE uintptr_t resolve_caller_gcc(uintptr_t pc, uintptr_t *fp_slot, int is_heap_direct) {
      if (!cfg_unwrap) return pc;
      if (FA_LIKELY(*fp_slot == pc)) {
          return resolve_caller_slot(fp_slot, is_heap_direct);
      }
      ULONG_PTR stack_lo, stack_hi;
      fa_get_stack_bounds(&stack_lo, &stack_hi);
      (void)stack_lo;
      for (int k = 1; k <= 8; k++) {
          if ((ULONG_PTR)(fp_slot + k + 1) > stack_hi) break;
          if (fp_slot[k] == pc) return resolve_caller_slot(fp_slot + k, is_heap_direct);
      }
      return pc;
  }
  #define FA_RESOLVE_CALLER(is_heap) \
      resolve_caller_gcc((uintptr_t)__builtin_return_address(0), ((uintptr_t *)__builtin_frame_address(0)) + 1, (is_heap))
#endif
