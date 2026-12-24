// ============================================================================
// Process Check
// ============================================================================

static int is_target_process(void) {
    if (env_flag("FA_FORCE_INIT", 0)) return 1;
    char path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return 0;
    const char *base = path;
    for (DWORD i = 0; i < len; i++) {
        if (path[i] == '\\' || path[i] == '/') base = path + i + 1;
    }
    return starts_with_ci(base, "factorio");
}
