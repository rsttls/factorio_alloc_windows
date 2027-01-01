// ============================================================================
// Hooked Win32 Heap APIs (Intercepts Static /MT CRT Allocations in factorio.exe)
// ============================================================================
FA_HOOK_FN
static LPVOID WINAPI hook_HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes) {
    ensure_init();
    if (FA_LIKELY(hHeap == process_heap &&
                  (dwFlags & ~(HEAP_ZERO_MEMORY | HEAP_NO_SERIALIZE | HEAP_GENERATE_EXCEPTIONS)) == 0)) {
        uintptr_t caller = FA_RESOLVE_CALLER(1);
        void *p = dispatch_alloc((size_t)dwBytes, (dwFlags & HEAP_ZERO_MEMORY) != 0, caller);
        if (FA_UNLIKELY(!p)) {
            if (dwFlags & HEAP_GENERATE_EXCEPTIONS) RaiseException(STATUS_NO_MEMORY, 0, 0, NULL);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        }
        return p;
    }
    return orig_HeapAlloc ? orig_HeapAlloc(hHeap, dwFlags, dwBytes)
                          : HeapAlloc(hHeap, dwFlags, dwBytes);
}

FA_NOINLINE
static LPVOID heap_realloc_impl(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem, SIZE_T dwBytes, uintptr_t caller) {
    if (!lpMem) {
        return orig_HeapReAlloc ? orig_HeapReAlloc(hHeap, dwFlags, lpMem, dwBytes)
                                : HeapReAlloc(hHeap, dwFlags, lpMem, dwBytes);
    }

    size_t cap = 0;
    if (try_query_usable_size(lpMem, &cap)) {
        if (FA_UNLIKELY(cap == 0)) abort();
        int may_move = (dwFlags & HEAP_REALLOC_IN_PLACE_ONLY) == 0;
        if (dwBytes <= cap && shrink_in_place(lpMem, (size_t)dwBytes, cap, may_move)) return lpMem;
        void *np = may_move ? dispatch_alloc((size_t)dwBytes, 0, caller) : NULL;
        np = move_block(lpMem, cap, np, (size_t)dwBytes, (dwFlags & HEAP_ZERO_MEMORY) != 0);
        if (FA_UNLIKELY(!np)) {
            if (dwFlags & HEAP_GENERATE_EXCEPTIONS) RaiseException(STATUS_NO_MEMORY, 0, 0, NULL);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        }
        return np;
    }
    // Pre-hook or private-heap pointer: pass safely to original Windows HeapReAlloc
    return orig_HeapReAlloc ? orig_HeapReAlloc(hHeap, dwFlags, lpMem, dwBytes)
                            : HeapReAlloc(hHeap, dwFlags, lpMem, dwBytes);
}

FA_HOOK_FN
static LPVOID WINAPI hook_HeapReAlloc(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem, SIZE_T dwBytes) {
    ensure_init();
    uintptr_t caller = FA_RESOLVE_CALLER(1);
    return heap_realloc_impl(hHeap, dwFlags, lpMem, dwBytes, caller);
}

static BOOL WINAPI hook_HeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem) {
    if (!lpMem) return TRUE;
    if (try_dispatch_free(lpMem)) return TRUE;
    return orig_HeapFree ? orig_HeapFree(hHeap, dwFlags, lpMem)
                         : HeapFree(hHeap, dwFlags, lpMem);
}

static SIZE_T WINAPI hook_HeapSize(HANDLE hHeap, DWORD dwFlags, LPCVOID lpMem) {
    if (!lpMem) return (SIZE_T)-1;
    size_t cap = 0;
    if (try_query_usable_size(lpMem, &cap)) {
        return (cap > 0) ? (SIZE_T)cap : (SIZE_T)-1;
    }
    return orig_HeapSize ? orig_HeapSize(hHeap, dwFlags, lpMem)
                         : HeapSize(hHeap, dwFlags, lpMem);
}

// ============================================================================
// Hooked Dynamic UCRT / MSVC CRT APIs (for /MD builds or dynamically linked DLLs)
// ============================================================================
FA_HOOK_FN
static void *__cdecl hook_malloc(size_t size) {
    return dispatch_alloc(size, 0, FA_RESOLVE_CALLER(0));
}

FA_HOOK_FN
static void *__cdecl hook_calloc(size_t n, size_t size) {
    if (n != 0 && size > ((size_t)-1) / n) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    return dispatch_alloc(n * size, 1, FA_RESOLVE_CALLER(0));
}

FA_NOINLINE
static void *crt_realloc_impl(void *p, size_t size, uintptr_t caller) {
    if (!p) return dispatch_alloc(size, 0, caller);
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) {
        if (FA_UNLIKELY(cap == 0)) abort();
        if (size == 0) {
            (void)try_dispatch_free(p);
            return NULL;
        }
        if (size <= cap && shrink_in_place(p, size, cap, 1)) return p;
        return move_block(p, cap, dispatch_alloc(size, 0, caller), size, 0);
    }
    if (size == 0) {
        if (orig_free) orig_free(p);
        return NULL;
    }
    return orig_realloc ? orig_realloc(p, size) : NULL;
}

FA_HOOK_FN
static void *__cdecl hook_realloc(void *p, size_t size) {
    return crt_realloc_impl(p, size, FA_RESOLVE_CALLER(0));
}

FA_NOINLINE
static void *crt_recalloc_impl(void *p, size_t n, size_t size, uintptr_t caller) {
    if (n != 0 && size > ((size_t)-1) / n) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    size_t total = n * size;
    if (!p) return dispatch_alloc(total, 1, caller);
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) {
        if (FA_UNLIKELY(cap == 0)) abort();
        if (total == 0) {
            (void)try_dispatch_free(p);
            return NULL;
        }
        if (total <= cap && shrink_in_place(p, total, cap, 1)) return p;
        return move_block(p, cap, dispatch_alloc(total, 0, caller), total, 1);
    }
    if (total == 0) {
        if (orig_free) orig_free(p);
        return NULL;
    }
    return orig_recalloc ? orig_recalloc(p, n, size) : NULL;
}

FA_HOOK_FN
static void *__cdecl hook_recalloc(void *p, size_t n, size_t size) {
    return crt_recalloc_impl(p, n, size, FA_RESOLVE_CALLER(0));
}

static void __cdecl hook_free(void *p) {
    if (!p) return;
    if (try_dispatch_free(p)) return;
    if (orig_free) orig_free(p);
}

static size_t __cdecl hook_msize(void *p) {
    if (!p) {
        fa_set_errno(EINVAL);
        return (size_t)-1;
    }
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) {
        if (cap == 0) {
            fa_set_errno(EINVAL);
            return (size_t)-1;
        }
        return cap;
    }
    return orig_msize ? orig_msize(p) : (size_t)-1;
}

static void *__cdecl hook_expand(void *p, size_t size) {
    if (!p) {
        fa_set_errno(EINVAL);
        return NULL;
    }
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) {
        if (FA_UNLIKELY(cap == 0)) abort();
        return (size <= cap && shrink_in_place(p, size, cap, 0)) ? p : NULL;
    }
    return orig_expand ? orig_expand(p, size) : NULL;
}

// Behind the exported fa_aligned functions
FA_NOINLINE
static void *aligned_realloc_impl(void *p, size_t size, size_t align, uintptr_t caller) {
    if (FA_UNLIKELY(align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30))) {
        fa_set_errno(EINVAL);
        return NULL;
    }
    if (!p) return dispatch_aligned_alloc(align, size, 0, caller);
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) {
        if (FA_UNLIKELY(cap == 0)) abort();
        if (size == 0) {
            (void)try_dispatch_free(p);
            return NULL;
        }
        int fits = size <= cap && ((uintptr_t)p & (align - 1ULL)) == 0;
        if (fits && shrink_in_place(p, size, cap, 1)) return p;
        void *np = dispatch_aligned_alloc(align, size, 0, caller);
        return (np || fits) ? move_block(p, cap, np, size, 0) : NULL;
    }
    fa_set_errno(EINVAL);
    return NULL;
}

FA_NOINLINE
static void *aligned_recalloc_impl(void *p, size_t n, size_t size, size_t align, uintptr_t caller) {
    if (FA_UNLIKELY(align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30))) {
        fa_set_errno(EINVAL);
        return NULL;
    }
    if (n != 0 && size > ((size_t)-1) / n) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    size_t total = n * size;
    if (!p) return dispatch_aligned_alloc(align, total, 1, caller);
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) {
        if (FA_UNLIKELY(cap == 0)) abort();
        if (total == 0) {
            (void)try_dispatch_free(p);
            return NULL;
        }
        int fits = total <= cap && ((uintptr_t)p & (align - 1ULL)) == 0;
        if (fits && shrink_in_place(p, total, cap, 1)) return p;
        void *np = dispatch_aligned_alloc(align, total, 0, caller);
        return (np || fits) ? move_block(p, cap, np, total, 1) : NULL;
    }
    fa_set_errno(EINVAL);
    return NULL;
}

FA_NOINLINE
static void *cpp_new_impl(size_t size, uintptr_t caller) {
    int saved_local = 0, saved_ucrt = 0, has_ucrt = 0;
    fa_save_errno(&saved_local, &saved_ucrt, &has_ucrt);
    void *p = dispatch_alloc(size, 0, caller);
    if (FA_LIKELY(p != NULL)) {
        fa_restore_errno(saved_local, saved_ucrt, has_ucrt);
        return p;
    }
    if (orig_new) return orig_new(size);
    abort();
}

FA_HOOK_FN
static void *__cdecl hook_new(size_t size) {
    return cpp_new_impl(size, FA_RESOLVE_CALLER(0));
}

FA_HOOK_FN
static void *__cdecl hook_new_nothrow(size_t size, const void *nt) {
    (void)nt;
    return dispatch_alloc(size, 0, FA_RESOLVE_CALLER(0));
}

static void __cdecl hook_delete(void *p) {
    if (!p) return;
    if (try_dispatch_free(p)) return;
    if (orig_delete) orig_delete(p);
    else if (orig_free) orig_free(p);
}

static void __cdecl hook_delete_sized(void *p, size_t s) {
    if (!p) return;
    if (try_dispatch_free(p)) return;
    if (orig_delete_sized) orig_delete_sized(p, s);
    else if (orig_delete) orig_delete(p);
    else if (orig_free) orig_free(p);
}

// ============================================================================
// PE Import Address Table (IAT) Patcher (Zero External Hooking Libraries)
// ============================================================================
static void patch_iat_entry(void **slot, void *replacement, void **save_orig) {
    if (*slot == replacement) return;
    DWORD old_prot = 0;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old_prot)) return;
    if (save_orig && !*save_orig) {
        *save_orig = *slot;
    }
    fa_atomic_store_u64((volatile uint64_t *)slot, (uint64_t)(uintptr_t)replacement);
    VirtualProtect(slot, sizeof(void *), old_prot, &old_prot);
}

static void hook_module_iat(HMODULE mod, int allocs) {
    if (!mod || mod == self_hmod) return;
    static volatile int32_t dll_pinned = 0;
    if (fa_atomic_cas_i32(&dll_pinned, 0, 1)) {
        HMODULE pinned = NULL;
        (void)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                 (LPCSTR)(uintptr_t)&hook_module_iat, &pinned);
    }
    uint8_t *base = (uint8_t *)mod;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir->VirtualAddress == 0 || dir->Size == 0) return;

    const IMAGE_IMPORT_DESCRIPTOR *imp = (const IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);
    for (; imp->Name != 0; imp++) {
        if (imp->OriginalFirstThunk == 0 || imp->FirstThunk == 0) continue;
        const char *dll = (const char *)(base + imp->Name);
        int is_heap_dll = (streq_ci(dll, "kernel32.dll") ||
                           streq_ci(dll, "ntdll.dll") ||
                           starts_with_ci(dll, "api-ms-win-core-heap-"));
        int is_crt_dll  = (streq_ci(dll, "ucrtbase.dll") ||
                           starts_with_ci(dll, "api-ms-win-crt-heap-") ||
                           starts_with_ci(dll, "vcruntime140") ||
                           starts_with_ci(dll, "msvcr"));
        if (!is_heap_dll && !is_crt_dll) continue;

        const IMAGE_THUNK_DATA64 *orig_th = (const IMAGE_THUNK_DATA64 *)(base + imp->OriginalFirstThunk);
        IMAGE_THUNK_DATA64 *iat_th        = (IMAGE_THUNK_DATA64 *)(base + imp->FirstThunk);

        for (; orig_th->u1.AddressOfData != 0; orig_th++, iat_th++) {
            if (IMAGE_SNAP_BY_ORDINAL64(orig_th->u1.Ordinal)) continue;
            const IMAGE_IMPORT_BY_NAME *ibn = (const IMAGE_IMPORT_BY_NAME *)(base + orig_th->u1.AddressOfData);
            const char *fn = (const char *)ibn->Name;
            void **slot = (void **)&iat_th->u1.Function;
            // HeapReAlloc never allocates from the pool for a block that is not from there
            int is_alloc = (strstr(fn, "lloc") && !strstr(fn, "ReAlloc")) ||
                           strncmp(fn, "??2", 3) == 0 || strncmp(fn, "??_U", 4) == 0;
            if (is_alloc != allocs) continue;

            if (is_heap_dll) {
                if (strcmp(fn, "HeapAlloc") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapAlloc, (void **)&orig_HeapAlloc);
                } else if (strcmp(fn, "RtlAllocateHeap") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapAlloc, NULL);
                } else if (strcmp(fn, "HeapReAlloc") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapReAlloc, (void **)&orig_HeapReAlloc);
                } else if (strcmp(fn, "RtlReAllocateHeap") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapReAlloc, NULL);
                } else if (strcmp(fn, "HeapFree") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapFree, (void **)&orig_HeapFree);
                } else if (strcmp(fn, "RtlFreeHeap") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapFree, NULL);
                } else if (strcmp(fn, "HeapSize") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapSize, (void **)&orig_HeapSize);
                } else if (strcmp(fn, "RtlSizeHeap") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_HeapSize, NULL);
                }
            }
            // _aligned_malloc and its relatives are not hooked. The CRT keeps a header in front
            // of these blocks, and other libraries would look for it in front of ours.
            if (is_crt_dll) {
                if (strcmp(fn, "malloc") == 0 || strcmp(fn, "_malloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_malloc, (void **)&orig_malloc);
                } else if (strcmp(fn, "??2@YAPEAX_K@Z") == 0 || strcmp(fn, "??_U@YAPEAX_K@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_new, (void **)&orig_new);
                } else if (strcmp(fn, "??2@YAPEAX_KAEBUnothrow_t@std@@@Z") == 0 ||
                           strcmp(fn, "??_U@YAPEAX_KAEBUnothrow_t@std@@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_new_nothrow, NULL);
                } else if (strcmp(fn, "calloc") == 0 || strcmp(fn, "_calloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_calloc, (void **)&orig_calloc);
                } else if (strcmp(fn, "realloc") == 0 || strcmp(fn, "_realloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_realloc, (void **)&orig_realloc);
                } else if (strcmp(fn, "free") == 0 || strcmp(fn, "_free_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_free, (void **)&orig_free);
                } else if (strcmp(fn, "??3@YAXPEAX@Z") == 0 || strcmp(fn, "??_V@YAXPEAX@Z") == 0 ||
                           strcmp(fn, "??3@YAXPEAXAEBUnothrow_t@std@@@Z") == 0 ||
                           strcmp(fn, "??_V@YAXPEAXAEBUnothrow_t@std@@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_delete, (void **)&orig_delete);
                } else if (strcmp(fn, "??3@YAXPEAX_K@Z") == 0 || strcmp(fn, "??_V@YAXPEAX_K@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_delete_sized, (void **)&orig_delete_sized);
                } else if (strcmp(fn, "_msize") == 0 || strcmp(fn, "_msize_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_msize, (void **)&orig_msize);
                } else if (strcmp(fn, "_recalloc") == 0 || strcmp(fn, "_recalloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_recalloc, (void **)&orig_recalloc);
                } else if (strcmp(fn, "_expand") == 0 || strcmp(fn, "_expand_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_expand, (void **)&orig_expand);
                }
            }
        }
    }
}

static void install_process_hooks(void) {
    static const char *const crt_mods[] = {
        "ucrtbase.dll", "ucrtbased.dll", "msvcrt.dll",
        "msvcr80.dll", "msvcr90.dll", "msvcr100.dll", "msvcr110.dll", "msvcr120.dll",
        "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll"
    };
    // All modules learn to free our blocks before the first one allocates them. Other
    // threads already run when the library is injected into a running program.
    for (int allocs = 0; allocs < 2; allocs++) {
        hook_module_iat(GetModuleHandleA(NULL), allocs);
        for (size_t i = 0; i < sizeof(crt_mods) / sizeof(crt_mods[0]); i++) {
            HMODULE hm = GetModuleHandleA(crt_mods[i]);
            if (hm) hook_module_iat(hm, allocs);
        }
    }
    if (!fa_2128 && (cfg_en_lazy || cfg_radar_queue || cfg_ac_spawn || cfg_tl_schedule ||
                     cfg_repack || cfg_eol_pred || cfg_ins_stacks || cfg_craft_step ||
                     cfg_hub_counts || cfg_craft_items || cfg_orbit_slots || cfg_craft_flow ||
                     cfg_chart_batch || cfg_ac_nurbs || cfg_ac_blend || cfg_eol_win ||
                     cfg_cb_skip || cfg_eol_sort)) fa_2128 = fa_match_2128();
    install_cbm_worker();
    install_cb_skip_detours();
    install_en_detours();
    install_eol_opt_detours();
    install_radar_detour();
    install_radar_scan_detour();
    install_chart_batch();
    install_ac_nurbs();
    install_ac_blend();
    if (fa_2128 && cfg_ac_spawn) ac_spawn_active = ac_spawn_install();
    if (fa_2128 && cfg_tl_schedule) tl_schedule_active = tl_install();
    if (fa_2128 && cfg_repack) repack_active = repack_install();
    if (fa_2128 && cfg_ins_stacks) ins_stacks_active = ins_stacks_install();
    if (fa_2128 && cfg_craft_step) craft_step_active = cstep_install();
    if (fa_2128 && cfg_hub_counts) hub_counts_active = hub_counts_install();
    if (fa_2128 && cfg_craft_items) craft_items_active = fa_craft_items_install();
    if (fa_2128 && cfg_orbit_slots) orbit_active = orbit_install();
    if (fa_2128 && cfg_craft_flow) craft_flow_active = fa_craft_flow_install();
}
