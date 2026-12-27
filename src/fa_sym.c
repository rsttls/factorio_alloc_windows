// ============================================================================
// Exception Directory Lookup, Function Arena Grouping & Process Check
// ============================================================================

// Exception directory entry of the program that contains pc, or NULL
static const RUNTIME_FUNCTION *exe_entry_at(uintptr_t pc) {
    uintptr_t rva = pc - exe_base;
    if (rva >= exe_image_size) return NULL;
    uint32_t lo = 0, hi = exe_func_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (exe_funcs[mid].EndAddress <= rva) lo = mid + 1U;
        else hi = mid;
    }
    return (lo < exe_func_count && exe_funcs[lo].BeginAddress <= rva) ? &exe_funcs[lo] : NULL;
}

// Entry of the whole function around pc. The compiler can move parts of a function away,
// their entries are chained to the one of the function.
static const RUNTIME_FUNCTION *exe_function_at(uintptr_t pc) {
    const RUNTIME_FUNCTION *rf = exe_entry_at(pc);
    for (int depth = 0; rf && depth < 64; depth++) {
        if (rf->UnwindData & 1U) {
            rf = (const RUNTIME_FUNCTION *)(exe_base + (rf->UnwindData & ~1U));
            continue;
        }
        const FA_UNWIND_INFO *ui = (const FA_UNWIND_INFO *)(exe_base + rf->UnwindData);
        if (!(ui->Flags & FA_UNW_FLAG_CHAININFO)) break;
        rf = (const RUNTIME_FUNCTION *)&ui->UnwindCode[(ui->CountOfCodes + 1U) & ~1U];
    }
    return rf;
}

// Size of the function that starts at `fn`, zero if it does not start there
static uint32_t exe_function_size(uintptr_t fn) {
    const RUNTIME_FUNCTION *rf = exe_entry_at(fn);
    if (!rf || exe_base + rf->BeginAddress != fn || exe_function_at(fn) != rf) return 0;
    return rf->EndAddress - rf->BeginAddress;
}

// Full contiguous size of a function that MSVC split into multiple chained .pdata entries
static uint32_t exe_full_function_size(uintptr_t fn) {
    const RUNTIME_FUNCTION *rf = exe_entry_at(fn);
    if (!rf || exe_base + rf->BeginAddress != fn || exe_function_at(fn) != rf) return 0;
    uint32_t end_rva = rf->EndAddress;
    const RUNTIME_FUNCTION *cur = rf + 1;
    const RUNTIME_FUNCTION *lim = exe_funcs + exe_func_count;
    while (cur < lim && cur->BeginAddress == end_rva) {
        const RUNTIME_FUNCTION *root = exe_function_at(exe_base + cur->BeginAddress);
        if (!root || root->BeginAddress != rf->BeginAddress) break;
        end_rva = cur->EndAddress;
        cur++;
    }
    if (end_rva <= rf->BeginAddress || !exe_text_range(fn, end_rva - rf->BeginAddress)) return 0;
    return end_rva - rf->BeginAddress;
}

static uint16_t func_arena_find(uint64_t fkey) {
    uint32_t idx = (uint32_t)(hash64(fkey) & (FUNC_ARENA_SIZE - 1U));
    for (uint32_t pr = 0; pr < 256U; pr++) {
        uint64_t k = func_arena_table[idx].key;
        if (k == fkey) return func_arena_table[idx].arena_id;
        if (k == 0) return 0xFFFFU;
        idx = (idx + 1U) & (FUNC_ARENA_SIZE - 1U);
    }
    return 0xFFFFU;
}

static void func_arena_insert(uint64_t fkey, uint16_t aid) {
    uint32_t idx = (uint32_t)(hash64(fkey) & (FUNC_ARENA_SIZE - 1U));
    for (uint32_t pr = 0; pr < 256U; pr++) {
        if (func_arena_table[idx].key == 0) {
            func_arena_table[idx].key      = fkey;
            func_arena_table[idx].arena_id = aid;
            return;
        }
        idx = (idx + 1U) & (FUNC_ARENA_SIZE - 1U);
    }
}

static int has_factorio_name(void) {
    char path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return 0;
    const char *base = path;
    for (DWORD i = 0; i < len; i++) {
        if (path[i] == '\\' || path[i] == '/') base = path + i + 1;
    }
    return starts_with_ci(base, "factorio");
}

static int is_target_process(int *preset_default) {
    // Forcing the allocator into a test or another program should not opt
    // that program into Factorio-specific code patches.
    int factorio = has_factorio_name();
    if (preset_default) *preset_default = factorio;
    return factorio || env_flag("FA_FORCE_INIT", 0);
}
