// ============================================================================
// Public API Exports for Standalone DLL Injection / Custom Harnesses
// ============================================================================

FA_EXPORT FA_HOOK_FN void *__cdecl fa_malloc(size_t s) {
    return dispatch_alloc(s, 0, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_calloc(size_t n, size_t s) {
    if (n != 0 && s > ((size_t)-1) / n) { fa_set_errno(ENOMEM); return NULL; }
    return dispatch_alloc(n * s, 1, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_realloc(void *p, size_t s) {
    return crt_realloc_impl(p, s, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_recalloc(void *p, size_t n, size_t s) {
    return crt_recalloc_impl(p, n, s, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_aligned_malloc(size_t s, size_t align) {
    return dispatch_aligned_alloc(align, s, 0, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_aligned_realloc(void *p, size_t s, size_t align) {
    return aligned_realloc_impl(p, s, align, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_aligned_recalloc(void *p, size_t n, size_t s, size_t align) {
    return aligned_recalloc_impl(p, n, s, align, FA_RESOLVE_CALLER(0));
}
FA_EXPORT void   __cdecl fa_aligned_free(void *p) { (void)try_dispatch_free(p); }
FA_EXPORT void   __cdecl fa_free(void *p)         { hook_free(p); }
FA_EXPORT size_t __cdecl fa_usable_size(void *p) {
    if (!p) return 0;
    size_t cap = 0;
    if (try_query_usable_size(p, &cap)) return cap;
    return orig_msize ? orig_msize(p) : 0;
}
FA_EXPORT void   __cdecl fa_install_hooks(void) {
    ensure_init();
    fa_claim_main_thread();
    install_process_hooks();
}

// ============================================================================
// Optional Drop-In `version.dll` Proxy (-DFA_PROXY_VERSION)
// ============================================================================
// Loads the real %SystemRoot%\System32\version.dll lazily (outside DllMain
// loader lock!) and forwards all 17 exported version.dll APIs transparently.
#ifdef FA_PROXY_VERSION

static HMODULE real_version_dll;

// Takes no lock of its own. A thread in DllMain holds the loader lock and would wait for
// ours, while its owner waits for the loader lock. Loading twice returns the same module.
static HMODULE get_real_version_dll(void) {
    HMODULE h = (HMODULE)(uintptr_t)fa_atomic_load_u64((volatile uint64_t *)&real_version_dll);
    if (FA_LIKELY(h != NULL)) return h;
    WCHAR sysdir[MAX_PATH];
    UINT n = GetSystemDirectoryW(sysdir, MAX_PATH - 16);
    if (n > 0 && n < MAX_PATH - 16) {
        if (sysdir[n - 1] == L'\\') n--;
        memcpy(sysdir + n, L"\\version.dll", sizeof(L"\\version.dll"));
        h = LoadLibraryW(sysdir);
        if (h) fa_atomic_store_u64((volatile uint64_t *)&real_version_dll, (uint64_t)(uintptr_t)h);
    }
    return h;
}

#define VER_FWD(ret, name, params, args, failval) \
    typedef ret (WINAPI *PFN_##name) params; \
    FA_EXPORT ret WINAPI name params { \
        static volatile uint64_t _pfn_raw = 0; \
        PFN_##name _pfn = (PFN_##name)(uintptr_t)fa_atomic_load_u64(&_pfn_raw); \
        if (FA_UNLIKELY(!_pfn)) { \
            HMODULE _ver_mod = get_real_version_dll(); \
            if (_ver_mod) { \
                _pfn = (PFN_##name)(uintptr_t)GetProcAddress(_ver_mod, #name); \
                if (_pfn) fa_atomic_store_u64(&_pfn_raw, (uint64_t)(uintptr_t)_pfn); \
            } \
        } \
        return _pfn ? _pfn args : (failval); \
    }

VER_FWD(BOOL,  GetFileVersionInfoA,      (LPCSTR a, DWORD b, DWORD c, LPVOID d), (a, b, c, d), FALSE)
VER_FWD(BOOL,  GetFileVersionInfoW,      (LPCWSTR a, DWORD b, DWORD c, LPVOID d), (a, b, c, d), FALSE)
VER_FWD(BOOL,  GetFileVersionInfoExA,    (DWORD f, LPCSTR a, DWORD b, DWORD c, LPVOID d), (f, a, b, c, d), FALSE)
VER_FWD(BOOL,  GetFileVersionInfoExW,    (DWORD f, LPCWSTR a, DWORD b, DWORD c, LPVOID d), (f, a, b, c, d), FALSE)
VER_FWD(DWORD, GetFileVersionInfoSizeA,  (LPCSTR a, LPDWORD b), (a, b), 0)
VER_FWD(DWORD, GetFileVersionInfoSizeW,  (LPCWSTR a, LPDWORD b), (a, b), 0)
VER_FWD(DWORD, GetFileVersionInfoSizeExA,(DWORD f, LPCSTR a, LPDWORD b), (f, a, b), 0)
VER_FWD(DWORD, GetFileVersionInfoSizeExW,(DWORD f, LPCWSTR a, LPDWORD b), (f, a, b), 0)
VER_FWD(BOOL,  GetFileVersionInfoByHandle,(DWORD a, HANDLE b, PVOID *c, PDWORD d), (a, b, c, d), FALSE)
VER_FWD(DWORD, VerFindFileA,             (DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPSTR e, PUINT f, LPSTR g, PUINT h), (a, b, c, d, e, f, g, h), 0)
VER_FWD(DWORD, VerFindFileW,             (DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPWSTR e, PUINT f, LPWSTR g, PUINT h), (a, b, c, d, e, f, g, h), 0)
VER_FWD(DWORD, VerInstallFileA,          (DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPCSTR f, LPSTR g, PUINT h), (a, b, c, d, e, f, g, h), 0)
VER_FWD(DWORD, VerInstallFileW,          (DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPCWSTR f, LPWSTR g, PUINT h), (a, b, c, d, e, f, g, h), 0)
VER_FWD(DWORD, VerLanguageNameA,         (DWORD a, LPSTR b, DWORD c), (a, b, c), 0)
VER_FWD(DWORD, VerLanguageNameW,         (DWORD a, LPWSTR b, DWORD c), (a, b, c), 0)
VER_FWD(BOOL,  VerQueryValueA,           (LPCVOID a, LPCSTR b, LPVOID *c, PUINT d), (a, b, c, d), FALSE)
VER_FWD(BOOL,  VerQueryValueW,           (LPCVOID a, LPCWSTR b, LPVOID *c, PUINT d), (a, b, c, d), FALSE)

#endif // FA_PROXY_VERSION

// ============================================================================
// DLL Entry Point
// ============================================================================
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    switch (fdwReason) {
        case DLL_PROCESS_ATTACH:
            self_hmod = hinstDLL;
            if (lpvReserved != NULL) {
                // Static import load runs on the process main thread
                if (fa_atomic_cas_i32(&main_thread_claimed, 0, 1)) {
                    tls_is_main = 1;
                }
            }
            if (is_target_process(NULL)) {
                ensure_init();
                // Hook main executable & already-loaded CRT IATs before mainCRTStartup runs
                install_process_hooks();
            }
            break;
        case DLL_THREAD_DETACH:
            en_sp_thread_detach();
            if ((uintptr_t)tls_wtls_ptr > 1ULL) {
                wtls_flush_thread(tls_wtls_ptr);
            } else {
                tls_wtls_ptr = WTLS_EXITED;
            }
            if (tls_is_main) {
                tls_is_main = 0;
                fa_atomic_store_i32(&main_thread_claimed, 0);
            }
            break;
        case DLL_PROCESS_DETACH:
            on_exit_stats(lpvReserved != NULL);
            break;
        default:
            break;
    }
    return TRUE;
}
