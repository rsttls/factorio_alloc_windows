// ============================================================================
// Initialization, Lifecycle & Allocation Dispatch
// ============================================================================

static void ensure_init(void) {
    if (fa_atomic_load_i32(&init_state) == 2) return;
    if (fa_atomic_cas_i32(&init_state, 0, 1)) {
        process_heap = GetProcessHeap();

        HMODULE hnt = GetModuleHandleA("ntdll.dll");
        if (hnt) {
            pRtlWaitOnAddress     = (PFN_RtlWaitOnAddress)(uintptr_t)GetProcAddress(hnt, "RtlWaitOnAddress");
            pRtlWakeAddressSingle = (PFN_RtlWakeAddressSingle)(uintptr_t)GetProcAddress(hnt, "RtlWakeAddressSingle");
            pRtlDllShutdownInProgress =
                (PFN_RtlDllShutdownInProgress)(uintptr_t)GetProcAddress(hnt, "RtlDllShutdownInProgress");
        }
        HMODULE hkb = GetModuleHandleA("kernelbase.dll");
        if (hkb) {
            pVirtualAlloc2 = (PFN_VirtualAlloc2)(uintptr_t)GetProcAddress(hkb, "VirtualAlloc2");
        }
        HMODULE hucrt = GetModuleHandleA("ucrtbase.dll");
        if (!hucrt) hucrt = GetModuleHandleA("msvcrt.dll");
        if (hucrt) {
            p_ucrt_errno = (PFN_errno)(uintptr_t)GetProcAddress(hucrt, "_errno");
        }

        HMODULE hExe = GetModuleHandleA(NULL);
        if (hExe) {
            exe_base = (uintptr_t)hExe;
            const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)hExe;
            if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
                const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)((const uint8_t *)hExe + dos->e_lfanew);
                if (nt->Signature == IMAGE_NT_SIGNATURE) {
                    exe_image_size = nt->OptionalHeader.SizeOfImage;
                    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
                    WORD nsec = nt->FileHeader.NumberOfSections;
                    for (WORD si = 0; si < nsec && exe_x_count < 4; si++) {
                        DWORD ch = sec[si].Characteristics;
                        if ((ch & IMAGE_SCN_MEM_EXECUTE) && (ch & IMAGE_SCN_MEM_READ)) {
                            uintptr_t s_off = sec[si].VirtualAddress;
                            uintptr_t vsz = sec[si].Misc.VirtualSize ? sec[si].Misc.VirtualSize : sec[si].SizeOfRawData;
                            uintptr_t s_end = s_off + vsz;
                            if (s_end > exe_image_size) s_end = exe_image_size;
                            if (s_end > s_off) {
                                exe_x_start[exe_x_count] = exe_base + s_off;
                                exe_x_end[exe_x_count]   = exe_base + s_end;
                                exe_x_count++;
                            }
                        }
                    }
                    const IMAGE_DATA_DIRECTORY *ex =
                        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
                    if (ex->VirtualAddress && ex->VirtualAddress < exe_image_size &&
                        ex->Size <= exe_image_size - ex->VirtualAddress) {
                        exe_funcs      = (const RUNTIME_FUNCTION *)(exe_base + ex->VirtualAddress);
                        exe_func_count = ex->Size / (DWORD)sizeof(RUNTIME_FUNCTION);
                    }
                }
            }
        }

        int preset_default;
        int target_proc  = is_target_process(&preset_default);
        cfg_pool_gb      = env_flag("FA_POOL_GB",      0);
        cfg_lazy         = env_flag("FA_LAZY",         1);
        cfg_unwrap       = env_flag("FA_UNWRAP",       1);
        cfg_promote      = env_flag("FA_PROMOTE",      32);
        cfg_pc_shift     = env_flag("FA_PC_SHIFT",     8);
        cfg_geom_slab    = env_flag("FA_GEOM_SLAB",    2);
        cfg_full_recycle = env_flag("FA_FULL_RECYCLE", 1);
        cfg_recycle_hyst = env_flag("FA_RECYCLE_HYST", 1);
        cfg_wtls         = env_flag("FA_WTLS",         1);
        cfg_color        = env_flag("FA_COLOR",        1);
        cfg_odd64        = env_flag("FA_ODD64",        1);
        cfg_align64      = env_flag("FA_ALIGN64",      1);
        cfg_slack_col    = env_flag("FA_SLACK_COLOR",  1);
        cfg_color_kb     = env_flag("FA_COLOR_KB",     4);
        cfg_even_color   = env_flag("FA_EVEN_COLOR",   1);
        cfg_a48          = env_flag("FA_A48",          0);
        cfg_a600         = env_flag("FA_A600",         1);
        cfg_allow_8b     = env_flag("FA_ALLOW_8B",     0);
        cfg_tight_big    = env_flag("FA_TIGHT",        0);
        cfg_next_fit     = env_flag("FA_NEXT_FIT",     1);
        cfg_sym          = env_flag("FA_SYM",          1);
        cfg_trim         = env_flag("FA_TRIM",         1);
        cfg_all_opt      = target_proc && env_flag("FA_ALL_OPT", env_flag("FA_OPT_ALL", preset_default)) > 0;
        cfg_pack_21 = target_proc ? env_flag("FA_PACK_21", cfg_all_opt ? 3 : 0) : 0;
        if (cfg_pack_21 < 0 || cfg_pack_21 > 3) cfg_pack_21 = 0;
        if (cfg_pack_21 >= 2 && !fa_2128) fa_2128 = fa_match_2128();
        int relaxed_default = (FA_DEFAULT_RELAXED) ? cfg_all_opt : 0;
        cfg_relaxed      = target_proc && env_flag("FA_RELAXED", relaxed_default) > 0;
        cfg_cb_opt       = target_proc ? env_flag("FA_CB_OPT",       cfg_all_opt ? fa_default_cb_mode() : 0) : 0;
        cfg_cb_skip      = target_proc ? env_flag("FA_CB_SKIP",      cfg_relaxed ? 1 : (cfg_all_opt ? 3 : 0)) : 0;
        if (cfg_cb_skip < 0 || cfg_cb_skip > 3) cfg_cb_skip = 0;
        cfg_cb_prep = cfg_cb_skip == 3 ? env_flag("FA_CB_PREP", cfg_all_opt) : 0;
        if (cfg_cb_prep < 0 || cfg_cb_prep > 2) cfg_cb_prep = 0;
        cfg_cb_prefetchw = env_flag("FA_CB_PREFETCHW", 1) == 1;
        cfg_cb_batch     = env_flag("FA_CB_BATCH",     64);
        cfg_cb_d1        = env_flag("FA_CB_D1",        16);
        cfg_cb_d2        = env_flag("FA_CB_D2",        10);
        cfg_cb_d3        = env_flag("FA_CB_D3",        4);
        cfg_en_opt       = target_proc ? env_flag("FA_EN_OPT",       cfg_all_opt ? 1 : 0) : 0;
        cfg_en_sparse    = target_proc ? env_flag("FA_EN_SPARSE",    cfg_all_opt ? 1 : 0) : 0;
        cfg_en_sparse_thresh = env_flag("FA_EN_SPARSE_THRESH", 25);
        cfg_en_window    = target_proc ? env_flag("FA_EN_WINDOW",    cfg_all_opt ? 1 : 0) : 0;
        cfg_en_lazy = target_proc ? env_flag("FA_EN_LAZY", cfg_all_opt ? 3 : 0) : 0;
        if (cfg_en_lazy != 2 && cfg_en_lazy != 3) cfg_en_lazy = 0;
        cfg_en_lazy_min = env_flag("FA_EN_LAZY_MIN", 64);
        if (cfg_en_lazy_min < 4) cfg_en_lazy_min = 4;
        if (cfg_en_lazy_min > 4096) cfg_en_lazy_min = 4096;
        cfg_en_window_min = env_flag("FA_EN_WINDOW_MIN", 4096);
        cfg_eol_opt      = target_proc ? env_flag("FA_EOL_OPT",      cfg_all_opt ? 2 : 0) : 0;
        cfg_eol_win      = target_proc ? env_flag("FA_EOL_WIN",     cfg_all_opt ? 4 : 0) : 0;
        if (cfg_eol_win != 4) cfg_eol_win = 0;
        cfg_eol_pred = target_proc ? env_flag("FA_EOL_PRED", cfg_all_opt) : 0;
        if (cfg_eol_pred < 0 || cfg_eol_pred > 2) cfg_eol_pred = 0;
        char pred_mask[32];
        DWORD mask_len = GetEnvironmentVariableA("FA_EOL_PRED_MASK", pred_mask, sizeof(pred_mask));
        if (mask_len && mask_len < sizeof(pred_mask)) cfg_eol_pred_mask = (int)strtoul(pred_mask, NULL, 0);
        cfg_eol_sort        = target_proc ? env_flag("FA_EOL_SORT", cfg_relaxed ? 7 : 0) : 0;
        cfg_eol_sort_period = target_proc ? env_flag("FA_EOL_SORT_PERIOD", 64) : 64;
        if (cfg_eol_sort < 0 || cfg_eol_sort > 9) cfg_eol_sort = 0;
        if (cfg_eol_sort_period < 1) cfg_eol_sort_period = 1;
        if (cfg_eol_sort_period > 4096) cfg_eol_sort_period = 4096;
        {
            char mbuf[32];
            DWORD mn = GetEnvironmentVariableA("FA_EOL_MASK", mbuf, (DWORD)sizeof(mbuf));
            if (mn > 0 && mn < sizeof(mbuf)) {
                cfg_eol_mask = (int)strtol(mbuf, NULL, 0);
            } else {
                cfg_eol_mask = 0;
            }
        }
        cfg_radar_opt    = target_proc ? env_flag("FA_RADAR_OPT",    cfg_all_opt ? 1 : 0) : 0;
        cfg_radar_queue = target_proc ? env_flag("FA_RADAR_QUEUE", cfg_all_opt) : 0;
        if (cfg_radar_queue < 0 || cfg_radar_queue > 2) cfg_radar_queue = 0;
        cfg_radar_scan = target_proc ? env_flag("FA_RADAR_SCAN", (cfg_all_opt || cfg_radar_queue) ? 4 : 0) : 0;
        if (cfg_radar_scan != 4) cfg_radar_queue = 0;
        cfg_ac_blend = target_proc ? env_flag("FA_AC_BLEND", cfg_all_opt ? 2 : 0) : 0;
        if (cfg_ac_blend != 2) cfg_ac_blend = 0;
        cfg_ac_nurbs = target_proc ? env_flag("FA_AC_NURBS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_ac_nurbs != 1) cfg_ac_nurbs = 0;
        cfg_chart_batch = target_proc ? env_flag("FA_CHART_BATCH", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_chart_batch != 1) cfg_chart_batch = 0;
        cfg_craft_flow = target_proc ? env_flag("FA_CRAFT_FLOW", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_craft_flow < 0 || cfg_craft_flow > 2) cfg_craft_flow = 0;
        cfg_orbit_slots = target_proc ? env_flag("FA_ORBIT_SLOTS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_orbit_slots < 0 || cfg_orbit_slots > 2) cfg_orbit_slots = 0;
        cfg_craft_items = target_proc ? env_flag("FA_CRAFT_ITEMS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_craft_items < 0 || cfg_craft_items > 2) cfg_craft_items = 0;
        cfg_hub_counts = target_proc ? env_flag("FA_HUB_COUNTS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_hub_counts < 0 || cfg_hub_counts > 2) cfg_hub_counts = 0;
        cfg_craft_step = target_proc ? env_flag("FA_CRAFT_STEP", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_craft_step < 0 || cfg_craft_step > 2) cfg_craft_step = 0;
        cfg_ins_stacks = target_proc ? env_flag("FA_INS_STACKS", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_ins_stacks < 0 || cfg_ins_stacks > 2) cfg_ins_stacks = 0;
        cfg_repack = target_proc ? env_flag("FA_REPACK", cfg_all_opt ? 2 : 0) : 0;
        if (cfg_repack < 0 || cfg_repack > 2) cfg_repack = 0;
        int window = env_flag("FA_TL_SCHED_WIN", 256);
        int threshold = env_flag("FA_TL_SCHED_THRESH", 64);
        tl_window = window < 1 ? 1 : window > 256 ? 256 : window;
        tl_threshold = threshold < 1 ? 1 : threshold > 65536 ? 65536 : threshold;
        cfg_tl_schedule = target_proc ? env_flag("FA_TL_SCHEDULE", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_tl_schedule < 0 || cfg_tl_schedule > 2) cfg_tl_schedule = 0;
        cfg_ac_spawn = target_proc ? env_flag("FA_AC_SPAWN", cfg_all_opt ? 1 : 0) : 0;
        if (cfg_ac_spawn < 0 || cfg_ac_spawn > 2) cfg_ac_spawn = 0;
        cfg_stats        = target_proc ? env_flag("FA_STATS", 0) : 0;
        cfg_stats_log    = target_proc ? env_flag("FA_STATS_LOG", preset_default) : 0;

        if (cfg_cb_opt < 0 || cfg_cb_opt > 3) cfg_cb_opt = 0;
        if (cfg_en_opt < 0 || cfg_en_opt > 3) cfg_en_opt = 0;
        if (cfg_en_sparse < 0 || cfg_en_sparse > 3) cfg_en_sparse = 0;
        if (cfg_en_sparse_thresh < 1) cfg_en_sparse_thresh = 1;
        if (cfg_en_sparse_thresh > 100) cfg_en_sparse_thresh = 100;
        if (cfg_en_window < 0 || cfg_en_window > 5) cfg_en_window = 0;
        if (cfg_en_window_min < 1) cfg_en_window_min = 1;
        if (cfg_eol_opt < 0 || cfg_eol_opt > 3) cfg_eol_opt = 0;
        if (cfg_radar_opt < 0 || cfg_radar_opt > 3) cfg_radar_opt = 0;
        if (cfg_radar_scan < 0 || cfg_radar_scan > 5) cfg_radar_scan = 0;
        if (cfg_cb_batch < 8) cfg_cb_batch = 8;
        if (cfg_cb_batch > 128) cfg_cb_batch = 128;
        if (cfg_cb_d1 < 0) cfg_cb_d1 = 0;
        if (cfg_cb_d2 < 0) cfg_cb_d2 = 0;
        if (cfg_cb_d3 < 0) cfg_cb_d3 = 0;
        if (cfg_cb_d2 > cfg_cb_d1) cfg_cb_d2 = cfg_cb_d1;
        if (cfg_cb_d3 > cfg_cb_d2) cfg_cb_d3 = cfg_cb_d2;

        if (cfg_pc_shift < 0) cfg_pc_shift = 0;
        if (cfg_pc_shift > 16) cfg_pc_shift = 16;
        if (cfg_color_kb < 0) cfg_color_kb = 0;
        if (cfg_color_kb > 60) cfg_color_kb = 60;
        if (cfg_pool_gb > (int)MAX_POOL_GB) cfg_pool_gb = (int)MAX_POOL_GB;

        size_t test_pool_bytes = 0;
#ifdef FA_TESTING
        test_fail_huge = env_flag("FA_TEST_FAIL_HUGE", 0);
        int test_pool_mb = env_flag("FA_TEST_POOL_MB", 0);
        if (test_pool_mb > (int)(MAX_POOL_GB << 10)) test_pool_mb = (int)(MAX_POOL_GB << 10);
        if (test_pool_mb > 0) test_pool_bytes = (size_t)test_pool_mb << 20;
#endif

        int has_lock_priv = (target_proc && cfg_pool_gb >= 0) ? enable_lock_memory_privilege() : 0;

        meta_pool  = (uint8_t *)VirtualAlloc(NULL, META_POOL_BYTES, MEM_RESERVE, PAGE_READWRITE);
        if (has_lock_priv && !TEST_FAIL_HUGE) {
            meta_lp_pool = (uint8_t *)VirtualAlloc(NULL, META_LP_BYTES,
                                                   MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
            pc_table     = (PcSite *)VirtualAlloc(NULL, PC_TABLE_SIZE * sizeof(PcSite),
                                                  MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
        }
        if (!pc_table) {
            pc_table   = (PcSite *)VirtualAlloc(NULL, PC_TABLE_SIZE * sizeof(PcSite),
                                                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        }
        if (!pc_table) {
            cfg_promote = 0;
        }
        if (cfg_sym && exe_func_count > 0 && cfg_promote > 0) {
            func_arena_table = (FuncArenaEntry *)VirtualAlloc(NULL, FUNC_ARENA_SIZE * sizeof(FuncArenaEntry),
                                                              MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        }

        size_t mapped_sz = 0;
        uint8_t *base = alloc_unified_pool(target_proc, has_lock_priv, test_pool_bytes, &mapped_sz);
        if (base) {
            page_metas = alloc_page_metas(mapped_sz, has_lock_priv, pool_large_budget);
            if (!page_metas) {
                VirtualFree(base, 0, MEM_RELEASE);
                base = NULL;
                mapped_sz = 0;
                pool_uses_placeholders = 0;
            }
        }

        uint32_t mapped_slices = (uint32_t)((mapped_sz + (1ULL << 30) - 1ULL) >> 30);
        for (uint32_t s = 0; s < MAX_POOL_GB; s++) {
            int32_t st = (pool_uses_placeholders && s < mapped_slices) ? 0 : 2;
            fa_atomic_store_i32(&slice_state[s], st);
        }

        pool_total_pages = (uint32_t)(mapped_sz >> PAGE_SHIFT);
        page_bm_set_range(0, pool_total_pages);

        if (base && !cfg_lazy && pool_uses_placeholders && pool_large_budget > 0) {
            fa_lock(&huge_lock);
            materialize_placeholders_up_to(base, mapped_sz, pool_large_budget);
            fa_unlock(&huge_lock);
            fa_lock(&pool_lock);
            fence_quarantined_pages_locked();
            fa_unlock(&pool_lock);
        }

        // Exact same tuned size-class table as Linux factorio_alloc.c
        uint32_t raw_slots[] = {
            16, 32, cfg_a48 ? 64U : 48U, 64, 80, 96, 112, 128,
            144, 160, 176, 192, 208, 224, 240, 256, 288, 304, 320,
            336, 352, 384, 416, 448, (cfg_pack_21 & 1) ? 464U : 448U, 480, 496,
            cfg_color ? 576U : 512U,
            (cfg_pack_21 & 1) ? 624U : (cfg_color ? 576U : 512U),
            cfg_a600 ? 640U : 608U,
            640, 704, 768, 896,
            cfg_color ? 1088U : 1024U,
            1216, 1280,
            cfg_odd64 ? 1472U : 1280U,
            1536,
            cfg_odd64 ? 1728U : 1536U,
            1792, 1920,
            cfg_color ? 2112U : 2048U,
            cfg_tight_big ? 2128U : (cfg_color ? 2240U : 2176U),
            2432,
            cfg_color ? 2624U : 2560U,
            2880, 3136,
            cfg_color ? 3648U : 3584U,
            cfg_color ? 4160U : 4096U,
            cfg_tight_big ? 4640U : 4672U,
            4864,
            cfg_color ? 5184U : 5120U,
            5696, 6208,
            cfg_color ? 8256U : 8192U,
            9792, 12352,
            cfg_color ? 16448U : 16384U,
            19520, 24640, 32832
        };

        uint32_t nraw = (uint32_t)(sizeof(raw_slots) / sizeof(raw_slots[0]));
        num_classes = 0;
        if (cfg_allow_8b) {
            class_8b = 0;
            class_slots[num_classes++] = 8;
        }
        for (uint32_t i = 0; i < nraw; i++) {
            uint32_t s = raw_slots[i];
            int keep_exact = ((cfg_pack_21 & 1) && (s == 464U || s == 624U)) ||
                             (cfg_tight_big && (s == 2128U || s == 4640U)) || (!cfg_a600 && s == 608U);
            if (!keep_exact) {
                if (cfg_align64 >= 2 && s >= 192U && (s & 63U) != 0) {
                    s = (s + 63U) & ~63U;
                } else if (cfg_align64 >= 1 && s >= 240U && (s & 63U) != 0) {
                    s = (s + 63U) & ~63U;
                }
                if (cfg_color && (s == 512U || s == 1024U || s == 2048U || s == 4096U)) {
                    s += 64U;
                }
                if (cfg_odd64 >= 2 && s >= 256U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                    s += 64U;
                } else if (cfg_odd64 >= 1 && s >= 512U && (s & 63U) == 0 && ((s >> 6) & 1U) == 0) {
                    s += 64U;
                }
            }
            if (num_classes > 0 && s <= class_slots[num_classes - 1]) continue;
            class_slots[num_classes++] = s;
        }

        for (uint32_t c = 0; c < num_classes; c++) {
            nursery_arena[c] = (uint16_t)c;
            init_arena((uint16_t)c, (uint8_t)c, class_slots[c], 0, 1);
        }
        // Created up front because promoted call sites can use up every arena id
        first_aligned_arena = (uint16_t)num_classes;
        for (uint32_t i = 0; i < ALIGNED_ARENAS; i++) {
            uint16_t aid = (uint16_t)(first_aligned_arena + i);
            init_arena(aid, 0xFF, 128U << i, 0, 1);
            arenas[aid].min_slab_pages = 1U;
            arenas[aid].no_color = 1U;
        }
        fa_atomic_store_u16(&next_arena, (uint16_t)(first_aligned_arena + ALIGNED_ARENAS));

        uint32_t cur_c = (class_8b == 0) ? 1U : 0U;
        size_lut[0] = (uint8_t)cur_c;
        for (uint32_t q = 1; q <= MAX_LUT_IDX; q++) {
            uint32_t max_req = q << 4;
            while (cur_c < num_classes && class_slots[cur_c] < max_req) {
                cur_c++;
            }
            size_lut[q] = (cur_c < num_classes) ? (uint8_t)cur_c : 0xFF;
        }

        pool_base = base;
        fa_atomic_store_u64(&pool_size, (uint64_t)mapped_sz);
        fa_atomic_store_i32(&init_state, 2);

        int cfg_inherit_stats = env_flag("FA_INHERIT_STATS", 0);
        if (target_proc && !cfg_inherit_stats) {
            if (cfg_stats) SetEnvironmentVariableA("FA_STATS", NULL);
            if (GetEnvironmentVariableA("FA_STATS_LOG", NULL, 0) > 0) {
                SetEnvironmentVariableA("FA_STATS_LOG", NULL);
            }
        }
    } else {
        while (fa_atomic_load_i32(&init_state) != 2) {
            FA_PAUSE();
        }
    }
}

static int fa_append_ascii_to_w(WCHAR *dst, size_t cap, size_t *io_len, const char *src) {
    size_t len = *io_len;
    while (*src) {
        if (len + 1U >= cap) return 0;
        dst[len++] = (WCHAR)(unsigned char)*src++;
    }
    dst[len] = L'\0';
    *io_len = len;
    return 1;
}

static HANDLE fa_open_stats_log(WCHAR *log_path, size_t log_cap,
                                WCHAR *latest_path, size_t latest_cap,
                                SYSTEMTIME *out_st) {
    WCHAR dir[MAX_PATH + 32];
    GetLocalTime(out_st);
    DWORD tn = GetTempPathW(MAX_PATH, dir);
    if (tn == 0 || tn >= MAX_PATH) return INVALID_HANDLE_VALUE;
    size_t dlen = (size_t)tn;
    if (dlen > 0 && dir[dlen - 1] != L'\\' && dir[dlen - 1] != L'/') {
        if (dlen + 1U >= sizeof(dir) / sizeof(dir[0])) return INVALID_HANDLE_VALUE;
        dir[dlen++] = L'\\';
        dir[dlen] = L'\0';
    }
    if (!fa_append_ascii_to_w(dir, sizeof(dir) / sizeof(dir[0]), &dlen, "falloc")) {
        return INVALID_HANDLE_VALUE;
    }
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return INVALID_HANDLE_VALUE;
    }
    if (dlen >= log_cap || dlen >= latest_cap) return INVALID_HANDLE_VALUE;
    memcpy(log_path, dir, (dlen + 1U) * sizeof(WCHAR));
    memcpy(latest_path, dir, (dlen + 1U) * sizeof(WCHAR));

    char fname[96];
    int fn = snprintf(fname, sizeof(fname),
                      "\\falloc_%04u%02u%02u_%02u%02u%02u_pid%lu.log",
                      (unsigned)out_st->wYear, (unsigned)out_st->wMonth, (unsigned)out_st->wDay,
                      (unsigned)out_st->wHour, (unsigned)out_st->wMinute, (unsigned)out_st->wSecond,
                      (unsigned long)GetCurrentProcessId());
    if (fn <= 0 || (size_t)fn >= sizeof(fname)) return INVALID_HANDLE_VALUE;

    size_t plen = dlen, llen = dlen;
    if (!fa_append_ascii_to_w(log_path, log_cap, &plen, fname) ||
        !fa_append_ascii_to_w(latest_path, latest_cap, &llen, "\\latest.log")) {
        return INVALID_HANDLE_VALUE;
    }
    return CreateFileW(log_path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

static void fa_emit_stats_raw(HANDLE hLog, int to_stderr, const char *s, size_t len) {
    if (to_stderr) write_stderr_raw(s, len);
    if (hLog != INVALID_HANDLE_VALUE && len > 0) {
        DWORD written = 0;
        WriteFile(hLog, s, (DWORD)len, &written, NULL);
    }
}

static void fa_emit_stats_sn(HANDLE hLog, int to_stderr, const char *buf, size_t cap, int n) {
    if (n <= 0) return;
    fa_emit_stats_raw(hLog, to_stderr, buf, (size_t)n < cap ? (size_t)n : cap - 1U);
}

static void fa_emit_top_arenas(HANDLE hLog, int to_stderr, int detail, uint16_t na) {
    int max_show = detail ? 128 : 25;
    uint16_t top[128];
    int top_n = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t pk_pages = fa_atomic_load_u32(&arenas[a].peak_pages);
        if (pk_pages == 0) continue;
        if (detail && pk_pages < 4U) continue;
        int ins;
        if (top_n == max_show) {
            if (pk_pages <= fa_atomic_load_u32(&arenas[top[max_show - 1]].peak_pages)) continue;
            ins = max_show - 1;
        } else {
            ins = top_n++;
        }
        while (ins > 0 && pk_pages > fa_atomic_load_u32(&arenas[top[ins - 1]].peak_pages)) {
            top[ins] = top[ins - 1];
            ins--;
        }
        top[ins] = a;
    }
    char buf[256];
    for (int i = 0; i < top_n; i++) {
        Arena *a = &arenas[top[i]];
        double pk_mib   = (double)fa_atomic_load_u32(&a->peak_pages) * 0.0625;
        double live_mib = (double)fa_atomic_load_u32(&a->live_pages) * 0.0625;
        uint64_t rel_pc = (uint64_t)a->caller_pc;
        if (exe_base && rel_pc >= (uint64_t)exe_base && rel_pc < (uint64_t)exe_base + (uint64_t)exe_image_size) {
            rel_pc -= (uint64_t)exe_base;
        }
        int n = snprintf(buf, sizeof(buf),
            "  #%2d slot=%5u B | peak=%6.1f MiB (end=%5.1f MiB) | %s rva=0x%" PRIx64 "\n",
            i + 1, (unsigned)a->slot_size, pk_mib, live_mib,
            a->is_nursery ? "nursery" : "dedic  ", rel_pc);
        fa_emit_stats_sn(hLog, to_stderr, buf, sizeof(buf), n);
    }
}

static void on_exit_stats(int is_process_exit) {
    // Only flush TLS magazine on explicit FreeLibrary; during ExitProcess (lpvReserved != NULL),
    // Windows may have forcefully terminated worker threads mid-lock.
    if (!is_process_exit && (uintptr_t)tls_wtls_ptr > 1ULL) {
        wtls_flush_thread(tls_wtls_ptr);
    }
    if (!is_process_exit) en_sp_thread_detach();
    if (fa_atomic_load_i32(&init_state) != 2) return;
    if (!cfg_stats && !cfg_stats_log) return;

    HANDLE hLog = INVALID_HANDLE_VALUE;
    WCHAR log_path[MAX_PATH + 64];
    WCHAR latest_path[MAX_PATH + 64];
    SYSTEMTIME st;
    if (cfg_stats_log) {
        hLog = fa_open_stats_log(log_path, sizeof(log_path) / sizeof(log_path[0]),
                                 latest_path, sizeof(latest_path) / sizeof(latest_path[0]),
                                 &st);
    }
    if (!cfg_stats && hLog == INVALID_HANDLE_VALUE) return;

    int to_stderr = (cfg_stats > 0);
    int detail_stderr = (cfg_stats >= 2);
    char buf[2048];

    if (hLog != INVALID_HANDLE_VALUE) {
        char exe_path[MAX_PATH];
        DWORD en = GetModuleFileNameA(NULL, exe_path, (DWORD)sizeof(exe_path));
        if (en == 0 || en >= sizeof(exe_path)) {
            exe_path[0] = '?';
            exe_path[1] = '\0';
        }
        const char *build = (fa_2128 == FA_2128_STANDALONE) ? "2.1.28-standalone"
                          : (fa_2128 == FA_2128_STEAM)      ? "2.1.28-steam"
                          :                                   "generic";
        int hn = snprintf(buf, sizeof(buf),
            "[FA-WIN] log: %04u-%02u-%02u %02u:%02u:%02u | pid=%lu | build=%s | exe=%s\n",
            (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
            (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
            (unsigned long)GetCurrentProcessId(), build, exe_path);
        fa_emit_stats_sn(hLog, 0, buf, sizeof(buf), hn);
    }

    uint64_t h1g = fa_atomic_load_u64(&pool_huge_1g_bytes);
    uint64_t l2m = fa_atomic_load_u64(&pool_large_2m_bytes);
    uint64_t c4k = fa_atomic_load_u64(&pool_4k_commit_bytes);
    uint64_t psz = fa_atomic_load_u64(&pool_size);
    uint32_t ppeak = fa_atomic_load_u32(&pool_peak_pages);
    uint32_t phw = fa_atomic_load_u32(&pool_high_water);
    uint64_t mlpb = fa_atomic_load_u64(&meta_lp_bump);
    uint64_t mb = fa_atomic_load_u64(&meta_bump);
    uint16_t na = fa_atomic_load_u16(&next_arena);

    int n = snprintf(buf, sizeof(buf),
        "\n[FA-WIN] 1GiB HugePages: %.2f GiB | 2MiB LargePages: %.2f GiB | 4KiB committed: %.2f GiB / %.1f GiB virtual\n"
        "[FA-WIN] peak-live: %.1f MiB | high-water: %.1f MiB | meta: %.1f MiB | arenas: %u/%u | wrap-misses: %u | "
        "flags: lazy=%d a64=%d odd64=%d pcsh=%d ckb=%d ecol=%d hyst=%d wtls=%d nf=%d sym=%d(%u entries) trim=%d "
        "cb=%d(b=%d,%d/%d/%d,on=%d) cbw=%d(state=0x%x)\n",
        (double)h1g / (1024.0 * 1024.0 * 1024.0),
        (double)l2m / (1024.0 * 1024.0 * 1024.0),
        (double)c4k / (1024.0 * 1024.0 * 1024.0),
        (double)psz / (1024.0 * 1024.0 * 1024.0),
        (double)ppeak * 0.0625,
        (double)phw * 0.0625,
        (double)(mlpb + mb) / (1024.0 * 1024.0),
        (unsigned)na, (unsigned)MAX_ARENAS,
        (unsigned)fa_atomic_load_u32(&stat_wrap_misses),
        cfg_lazy, cfg_align64, cfg_odd64, cfg_pc_shift, cfg_color_kb,
        cfg_even_color, cfg_recycle_hyst, cfg_wtls, cfg_next_fit,
        cfg_sym, func_arena_table ? (unsigned)exe_func_count : 0U, cfg_trim,
        cfg_cb_opt, cfg_cb_batch, cfg_cb_d1, cfg_cb_d2, cfg_cb_d3, cb_detour_active,
        cb_write_active, (unsigned)fa_cbm.goocb_state_off);
    if (n > 0) {
        size_t slen = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1U;
        if (to_stderr) write_stderr_raw(buf, slen);
        if (hLog != INVALID_HANDLE_VALUE && slen > 1U) {
            DWORD written = 0;
            WriteFile(hLog, buf + 1, (DWORD)(slen - 1U), &written, NULL);
        }
    }
    if (cfg_cb_opt && fa_cbm.valid) {
        n = snprintf(buf, sizeof(buf),
            "[FA-WIN] cbm:beg=0x%x,end=0x%x,tk=0x%x,mt=0x%x/0x%x,atm=0x%x,vt=%u,goocb=%d(0x%x/0x%x)\n",
            (unsigned)fa_cbm.begin_off, (unsigned)fa_cbm.end_off, (unsigned)fa_cbm.tick_off,
            (unsigned)fa_cbm.mt_out_off, (unsigned)fa_cbm.mt_stride, (unsigned)fa_cbm.atomic_off,
            (unsigned)fa_cbm.vt_idx, (int)fa_cbm.goocb_delta,
            (unsigned)fa_cbm.goocb_red_off, (unsigned)fa_cbm.goocb_grn_off);
        fa_emit_stats_sn(hLog, to_stderr, buf, sizeof(buf), n);
    } else if (cfg_cb_opt) {
        n = snprintf(buf, sizeof(buf), "[FA-WIN] cbm:off\n");
        fa_emit_stats_sn(hLog, to_stderr, buf, sizeof(buf), n);
    }
    n = snprintf(buf, sizeof(buf),
        "[FA-WIN] opts: all=%d rel=%d en=%d(on=%d) ensp=%d(on=%d,th=%d) enw=%d(on=%d,min=%d) "
        "eol=%d(n=%d) eols=%d(on=%d,p=%d) radar=%d(on=%d) rscan=%d(on=%d) "
        "eolw=%d(on=%d) acb=%d(on=%d) acn=%d(on=%d) chart=%d(on=%d) cbsk=%d(on=%d)\n",
        cfg_all_opt, cfg_relaxed, cfg_en_opt, en_detour_active,
        cfg_en_sparse, en_sparse_active, cfg_en_sparse_thresh,
        cfg_en_window, en_window_par_active, cfg_en_window_min,
        cfg_eol_opt, eol_opt_count,
        cfg_eol_sort, eol_sort_active, cfg_eol_sort_period,
        cfg_radar_opt, radar_opt_active,
        cfg_radar_scan, radar_scan_active,
        cfg_eol_win, eol_win_active, cfg_ac_blend, ac_blend_active,
        cfg_ac_nurbs, ac_nurbs_active, cfg_chart_batch, chart_batch_active,
        cfg_cb_skip, cb_skip_active);
    fa_emit_stats_sn(hLog, to_stderr, buf, sizeof(buf), n);
    if (cfg_stats >= 2 || hLog != INVALID_HANDLE_VALUE) {
        if (ac_blend_active || ac_nurbs_active || chart_batch_active) {
            n = snprintf(buf, sizeof(buf),
                "[FA-WIN] acb: rows_saved=%llu acn: samples=%llu chart: submitted=%llu drained=%llu\n",
                (unsigned long long)fa_atomic_load_u64(&ac_rows_saved),
                (unsigned long long)fa_atomic_load_u64(&ac_samples),
                (unsigned long long)fa_atomic_load_u64(&chart_submitted),
                (unsigned long long)fa_atomic_load_u64(&chart_drained));
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_cb_skip > 0) {
            fa_cb_skip_format_stats(buf, sizeof(buf));
            if (buf[0]) fa_emit_stats_raw(hLog, detail_stderr, buf, strlen(buf));
        }
        if (cfg_eol_pred) {
            n = snprintf(buf, sizeof(buf), "[FA EOL_PRED] mode=%d mask=0x%x labs=%llu/%llu thrusters=%llu/%llu\n",
                         cfg_eol_pred, eol_pred_active, eol_pred_hits[3], eol_pred_visits[3],
                         eol_pred_hits[12], eol_pred_visits[12]);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_eol_sort > 0) {
            fa_eol_sort_format_stats(buf, sizeof(buf));
            if (buf[0]) fa_emit_stats_raw(hLog, detail_stderr, buf, strlen(buf));
        }
        n = snprintf(buf, sizeof(buf), "[FA PACK_21] mode=%d refused_promotions=%u\n",
                     cfg_pack_21, refused_promotions);
        fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        if (cfg_craft_flow) {
            n = snprintf(buf, sizeof(buf), "[FA CRAFT_FLOW] mode=%d on=%d hits=%u misses=%u checks=%u mism=%u\n",
                         cfg_craft_flow, craft_flow_active, cflow_stats.hits, cflow_stats.misses,
                         cflow_stats.checks, cflow_stats.mism);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_orbit_slots) {
            n = snprintf(buf, sizeof(buf), "[FA ORBIT_SLOTS] mode=%d on=%d updates=%u hits=%u misses=%u bypass=%u checks=%u mism=%u\n",
                         cfg_orbit_slots, orbit_active, orbit_stats.updates, orbit_stats.hits,
                         orbit_stats.misses, orbit_stats.bypass, orbit_stats.checks, orbit_stats.mismatch);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_craft_items) {
            n = snprintf(buf, sizeof(buf), "[FA CRAFT_ITEMS] mode=%d on=%d take=%u give=%u missing=%u full=%u fallback=%u checks=%u mism=%u\n",
                         cfg_craft_items, craft_items_active, citems_stats.take, citems_stats.give,
                         citems_stats.missing, citems_stats.full, citems_stats.fallback,
                         citems_stats.checks, citems_stats.mism);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_hub_counts) {
            n = snprintf(buf, sizeof(buf), "[FA HUB_COUNTS] mode=%d on=%d hubs=%lu others=%lu slots=%lu checks=%lu mism=%lu\n",
                         cfg_hub_counts, hub_counts_active, hbc_stats.hubs, hbc_stats.others,
                         hbc_stats.slots, hbc_stats.checks, hbc_stats.mism);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_craft_step) {
            n = snprintf(buf, sizeof(buf), "[FA CRAFT_STEP] mode=%d on=%d fast=%llu fallback=%llu checks=%llu mism=%llu\n",
                         cfg_craft_step, craft_step_active, cstep_stats.fast, cstep_stats.fallback,
                         cstep_stats.checks, cstep_stats.mism);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_ins_stacks) {
            n = snprintf(buf, sizeof(buf), "[FA INS_STACKS] mode=%d on=%d scans=%llu stacks=%llu checks=%llu mism=%llu\n",
                         cfg_ins_stacks, ins_stacks_active, isk_stats.scans, isk_stats.stacks,
                         isk_stats.checks, isk_stats.mism);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_repack) {
            n = snprintf(buf, sizeof(buf), "[FA REPACK] mode=%d on=%d moved=%llu bytes=%llu\n",
                         cfg_repack, repack_active, repack_moved, repack_bytes);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_tl_schedule) {
            n = snprintf(buf, sizeof(buf), "[FA TL_SCHEDULE] mode=%d on=%d passes=%llu plans=%llu promoted=%llu\n",
                         cfg_tl_schedule, tl_schedule_active, tl_passes, tl_plans, tl_promoted);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        if (cfg_ac_spawn) {
            n = snprintf(buf, sizeof(buf), "[FA AC_SPAWN] mode=%d on=%d chunks=%llu tests=%llu offers=%llu checks=%llu mism=%llu\n",
                         cfg_ac_spawn, ac_spawn_active, spn_stats.chunks, spn_stats.tests,
                         spn_stats.offers, spn_stats.checks, spn_stats.mism);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        fa_en_sparse_format_stats(buf, sizeof(buf));
        if (buf[0]) fa_emit_stats_raw(hLog, detail_stderr, buf, strlen(buf));
        fa_en_window_format_stats(buf, sizeof(buf));
        if (buf[0]) fa_emit_stats_raw(hLog, detail_stderr, buf, strlen(buf));
        if (cfg_en_lazy) {
            n = snprintf(buf, sizeof(buf), "[FA EN_LAZY] mode=%d on=%d promotions=%llu hits=%llu checks=%llu mism=%llu\n",
                         cfg_en_lazy, en_lazy_active, en_lazy_promotions, en_lazy_hits,
                         en_lazy_checks, en_lazy_mismatches);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        fa_radar_format_stats(buf, sizeof(buf));
        if (buf[0]) fa_emit_stats_raw(hLog, detail_stderr, buf, strlen(buf));
        if (cfg_radar_queue) {
            n = snprintf(buf, sizeof(buf), "[FA RADAR_QUEUE] mode=%d on=%d builds=%llu hits=%llu holes=%llu checks=%llu mism=%llu unexpected=%llu\n",
                         cfg_radar_queue, rq_cache && !rq_disabled, rq_stats.builds, rq_stats.hits,
                         rq_stats.holes, rq_stats.checks, rq_stats.mismatches, rq_stats.unexpected);
            fa_emit_stats_sn(hLog, detail_stderr, buf, sizeof(buf), n);
        }
        fa_radar_scan_format_stats(buf, sizeof(buf));
        if (buf[0]) fa_emit_stats_raw(hLog, detail_stderr, buf, strlen(buf));
    }

    if (cfg_stats >= 2 && hLog != INVALID_HANDLE_VALUE) {
        fa_emit_top_arenas(hLog, 1, 1, na);
    } else {
        if (to_stderr) fa_emit_top_arenas(INVALID_HANDLE_VALUE, 1, detail_stderr, na);
        if (hLog != INVALID_HANDLE_VALUE) fa_emit_top_arenas(hLog, 0, 1, na);
    }

    if (hLog != INVALID_HANDLE_VALUE) {
        CloseHandle(hLog);
        CopyFileW(log_path, latest_path, FALSE);
    }
}

// ============================================================================
// Call-Site Lookup & Automatic Promotion
// ============================================================================

FA_INLINE uint16_t lookup_or_promote_arena(int bclass, uintptr_t caller) {
    if (cfg_promote <= 0 || !pc_table) return nursery_arena[bclass];

    int by_func = (func_arena_table != NULL);
    uintptr_t bucket_pc = by_func ? caller : (cfg_pc_shift ? (caller >> cfg_pc_shift) : caller);
    uint64_t key = (((uint64_t)(uint32_t)(bclass + 1)) << 48) |
                   ((uint64_t)bucket_pc & 0x0000FFFFFFFFFFFFULL);
    uint64_t h64 = hash64(key);
    uint32_t tidx = (uint32_t)(h64 & (TLS_PC_CACHE_SIZE - 1));
    if (FA_LIKELY(tls_pc_cache[tidx].key == key)) {
        return tls_pc_cache[tidx].arena_id;
    }

    uint32_t thresh = (class_slots[bclass] > 1024U)
                        ? ((uint32_t)cfg_promote >> 2)
                        : (uint32_t)cfg_promote;
    if (thresh < 2U) thresh = 2U;

    uint32_t idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    int hit_counted = 0;
    for (uint32_t pr = 0; pr < 16; pr++) {
        uint64_t k = fa_atomic_load_u64(&pc_table[idx].key);
        if (FA_LIKELY(k == key)) {
            uint16_t aid = fa_atomic_load_u16(&pc_table[idx].arena_id);
            if (FA_LIKELY(aid != 0xFFFFU)) {
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = fa_atomic_fetch_add_u32(&pc_table[idx].hits, 1U) + 1U;
            hit_counted = 1;
            if (FA_LIKELY(h < thresh)) return nursery_arena[bclass];
            break;
        }
        if (k == 0) break;
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }

    if (!fa_lock(&pc_lock)) return nursery_arena[bclass];
    idx = (uint32_t)(h64 & (PC_TABLE_SIZE - 1));
    for (uint32_t pr = 0; pr < 64; pr++) {
        uint64_t k = pc_table[idx].key;
        if (k == key) {
            if (pc_table[idx].arena_id != 0xFFFFU) {
                uint16_t aid = pc_table[idx].arena_id;
                fa_unlock(&pc_lock);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            uint32_t h = hit_counted
                             ? fa_atomic_load_u32(&pc_table[idx].hits)
                             : (fa_atomic_fetch_add_u32(&pc_table[idx].hits, 1U) + 1U);
            if (h >= thresh) {
                uint16_t aid = 0xFFFFU;
                uint64_t fkey = 0;
                // The return address can already belong to the next function, the call cannot
                const RUNTIME_FUNCTION *rf = by_func ? exe_function_at(caller - 1U) : NULL;
                if (rf) {
                    fkey = (((uint64_t)(uint32_t)(bclass + 1)) << 48) | rf->BeginAddress;
                    aid = func_arena_find(fkey);
                }
                if (aid == 0xFFFFU && next_arena < MAX_ARENAS) {
                    aid = next_arena;
                    uint32_t stride = class_slots[bclass];
                    if (stride == 256 && (cfg_pack_21 & 2) && rf && fa_2128) {
                        // Asteroid loader, AsteroidPrototype::createInternal and
                        // PortableRoboportProvider::loadLogisticCell allocate 256 bytes.
                        uint32_t fn = rf->BeginAddress;
                        int steam = fa_2128 == FA_2128_STEAM;
                        if (fn == (steam ? 0x17880e0U : 0x178a7a0U) ||
                            fn == (steam ? 0x3899b0U : 0x38e590U) ||
                            fn == (steam ? 0xc4d890U : 0xc54ff0U)) stride = 320;
                    }
                    init_arena(aid, (uint8_t)bclass, stride, caller, 0);
                    if (fkey) func_arena_insert(fkey, aid);
                    fa_atomic_store_u16(&next_arena, (uint16_t)(aid + 1U));
                }
                if (aid != 0xFFFFU) {
                    fa_atomic_store_u16(&pc_table[idx].arena_id, aid);
                    fa_unlock(&pc_lock);
                    tls_pc_cache[tidx].key = key;
                    tls_pc_cache[tidx].arena_id = aid;
                    return aid;
                }
            }
            if (next_arena >= MAX_ARENAS) {
                refused_promotions++;
                fa_atomic_store_u16(&pc_table[idx].arena_id, nursery_arena[bclass]);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = nursery_arena[bclass];
            }
            fa_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        if (k == 0) {
            pc_table[idx].hits = 1U;
            pc_table[idx].arena_id = 0xFFFFU;
            fa_atomic_store_u64(&pc_table[idx].key, key);
            fa_unlock(&pc_lock);
            return nursery_arena[bclass];
        }
        idx = (idx + 1U) & (PC_TABLE_SIZE - 1);
    }
    fa_unlock(&pc_lock);
    tls_pc_cache[tidx].key = key;
    tls_pc_cache[tidx].arena_id = nursery_arena[bclass];
    return nursery_arena[bclass];
}

FA_NOINLINE
static void *arena_alloc(uint16_t aid, size_t req_size, int zero) {
    if (FA_UNLIKELY(cfg_wtls && !tls_is_main)) {
        WtlsCache *wc = tls_wtls_ptr;
        if ((uintptr_t)wc > 1ULL) {
            WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
            if (FA_LIKELY(bk->count > 0 && bk->arena_id == aid)) {
                void *p = bk->ptrs[--bk->count];
                size_t ssz = arenas[aid].slot_size;
                if (zero) memset(p, 0, ssz);
                else if (req_size < ssz) memset((uint8_t *)p + req_size, 0, ssz - req_size);
                return p;
            }
        }
    }

    Arena *a = &arenas[aid];
    if (!fa_lock(&a->lock)) return os_arena_fallback_alloc(a, req_size, zero);

    uint32_t pidx;
    uint32_t fresh_pidx = 0xFFFFFFFFU; // new slab in pages that nobody used before
    while (FA_UNLIKELY(a->avail_len == 0)) {
        uint32_t spages = a->min_slab_pages;
        if (cfg_geom_slab > 0 && !a->is_nursery) {
            uint32_t max_p = (cfg_geom_slab >= 2) ? 32U : 16U;
            uint32_t shift = (a->slabs_minted < 5U) ? a->slabs_minted : 5U;
            spages <<= shift;
            if (spages > max_p) spages = max_p;
        }
        uint32_t min_sp = a->min_slab_pages;
        uint32_t slot_sz = a->slot_size;
        uint8_t no_col = a->no_color;
        fa_unlock(&a->lock);

        int is_fresh = 0;
        int32_t np = pool_alloc_pages(spages, &is_fresh);
        if (FA_UNLIKELY(np < 0 && spages > min_sp)) {
            spages = min_sp;
            np = pool_alloc_pages(spages, &is_fresh);
        }
        if (FA_UNLIKELY(np < 0)) {
            return os_arena_fallback_alloc(a, req_size, zero);
        }
        pidx = (uint32_t)np;
        size_t slab_bytes = (size_t)spages << PAGE_SHIFT;
        int want_ckb = (!no_col && cfg_color_kb > 0 && spages >= 8U);
        if (want_ckb && cfg_even_color) {
            int is_odd64 = (slot_sz >= 192U) && ((slot_sz & 63U) == 0) && (((slot_sz >> 6) & 1U) == 1U);
            if (is_odd64) want_ckb = 0;
        }
        size_t min_slack = want_ckb ? ((size_t)cfg_color_kb << 10) : 0ULL;
        size_t max_slack = (slab_bytes >> 4) & ~63ULL;
        if (min_slack > max_slack) min_slack = max_slack;

        uint32_t nslots = (uint32_t)((slab_bytes - min_slack) / slot_sz);
        if (nslots == 0U) nslots = 1U;
        size_t tail_slack = slab_bytes - (size_t)nslots * slot_sz;

        uint32_t full_w = nslots >> 6;
        uint32_t rem_b  = nslots & 63U;
        uint32_t nwords = full_w + (rem_b ? 1U : 0U);

        uint64_t *bm = (uint64_t *)meta_alloc((size_t)nwords * sizeof(uint64_t));
        if (FA_UNLIKELY(!bm)) {
            pool_free_pages(pidx, spages);
            return os_arena_fallback_alloc(a, req_size, zero);
        }
        for (uint32_t i = 0; i < full_w; i++) bm[i] = ~0ULL;
        if (rem_b) bm[full_w] = (1ULL << rem_b) - 1ULL;

        fa_lock(&a->lock);
        if (FA_UNLIKELY(a->avail_len > 0)) {
            fa_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            meta_free(bm, (size_t)nwords * sizeof(uint64_t));
            fa_lock(&a->lock);
            continue;
        }
        if (FA_UNLIKELY(!arena_heap_reserve(a))) {
            fa_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            meta_free(bm, (size_t)nwords * sizeof(uint64_t));
            return os_arena_fallback_alloc(a, req_size, zero);
        }

        uint16_t bias = 0;
        if (!no_col && cfg_slack_col && tail_slack >= 64ULL) {
            uint32_t max_lines = (uint32_t)(tail_slack >> 6);
            if (max_lines > 1023U) max_lines = 1023U;
            uint32_t seq = a->color_seq++;
            bias = (uint16_t)(((seq * 29U) % (max_lines + 1U)) << 6);
        }

        PageMeta *pm = &page_metas[pidx];
        pm->bm         = bm;
        pm->head_page  = pidx;
        pm->num_slots  = nslots;
        pm->free_count = nslots;
        pm->heap_pos   = 0xFFFFFFFFU;
        pm->base_bias  = bias;
        pm->hint_word  = 0;
        pm->arena_id   = aid;
        pm->slab_pages = (uint8_t)spages;

        arena_heap_push(a, pidx);

        for (uint32_t k = 1; k < spages; k++) {
            page_metas[pidx + k].head_page = pidx;
            fa_atomic_store_u8(&page_metas[pidx + k].kind, KIND_SLAB_TAIL);
        }
        fa_atomic_store_u8(&pm->kind, KIND_SLAB_HEAD);

        if (a->slabs_minted < 5U) a->slabs_minted++;
        a->slabs++;
        uint32_t lp = a->live_pages + spages;
        fa_atomic_store_u32(&a->live_pages, lp);
        if (lp > a->peak_pages) fa_atomic_store_u32(&a->peak_pages, lp);
        if (is_fresh) fresh_pidx = pidx;
        break;
    }

    pidx = a->avail_heap[0];
    // Stay on the slab of the previous allocation while it has room.
    // cur_pidx is reset under the arena lock once that slab empties, so it is always ours.
    if (cfg_next_fit && a->cur_pidx != 0xFFFFFFFFU) {
        PageMeta *cm = &page_metas[a->cur_pidx];
        if (cm->free_count > 0U) pidx = a->cur_pidx;
    }

    PageMeta *pm = &page_metas[pidx];
    uint64_t *bm = pm->bm;
    uint32_t nw = (pm->num_slots + 63U) >> 6;
    uint32_t w, b;
    if (cfg_next_fit && pidx == a->cur_pidx) {
        // Continue after the previous slot and wrap around
        uint32_t s0 = a->cur_slot + 1U;
        if (s0 >= pm->num_slots) s0 = 0;
        w = s0 >> 6;
        uint64_t bits = bm[w] & (~0ULL << (s0 & 63U));
        uint32_t steps = 0;
        while (!bits) {
            if (FA_UNLIKELY(++steps > nw)) {
                fa_unlock(&a->lock);
                abort();
            }
            if (++w >= nw) w = 0;
            bits = bm[w];
        }
        b = fa_ctz64(bits);
        uint64_t left = bm[w] & ~(1ULL << b);
        fa_atomic_store_u64(&bm[w], left);
        if (w == pm->hint_word && left == 0) pm->hint_word = (uint16_t)(w + 1U);
    } else {
        w = pm->hint_word;
        while (w < nw && bm[w] == 0) w++;
        if (FA_UNLIKELY(w >= nw)) {
            fa_unlock(&a->lock);
            abort();
        }
        uint64_t bits = bm[w];
        b = fa_ctz64(bits);
        uint64_t left = bits & (bits - 1ULL);
        fa_atomic_store_u64(&bm[w], left);
        pm->hint_word = (uint16_t)(left ? w : (w + 1U));
    }
    a->cur_pidx = pidx;
    a->cur_slot = (w << 6) + b;
    if (--pm->free_count == 0) {
        arena_heap_remove(a, pidx);
    }

    size_t ssz  = a->slot_size;
    size_t bias = pm->base_bias;
    fa_unlock(&a->lock);

    uint32_t slot = (w << 6) + b;
    void *p = pool_base + ((size_t)pidx << PAGE_SHIFT) + bias + (size_t)slot * ssz;
    // Invariant Z: keep slack zeroed on reused slots so HeapSize / _recalloc_base invariants hold
    if (pidx != fresh_pidx) {
        if (zero) memset(p, 0, ssz);
        else if (req_size < ssz) memset((uint8_t *)p + req_size, 0, ssz - req_size);
    }
    return p;
}

FA_INLINE int pick_base_class(size_t size) {
    if (FA_LIKELY(size <= 32832ULL)) {
        if (class_8b == 0 && size <= 8ULL) return 0;
        uint8_t c = size_lut[(size + 15ULL) >> 4];
        return (c == 0xFF) ? -1 : (int)c;
    }
    return -1;
}

FA_INLINE void fa_claim_main_thread(void) {
    if (FA_UNLIKELY(fa_atomic_load_i32_relaxed(&main_thread_claimed) == 0)) {
        if (fa_atomic_cas_i32(&main_thread_claimed, 0, 1)) {
            tls_is_main = 1;
        }
    }
}

FA_NOINLINE
static void *dispatch_alloc(size_t size, int zero, uintptr_t caller) {
    ensure_init();
    fa_claim_main_thread();
    if (FA_UNLIKELY(size > (1ULL << 46))) { fa_set_errno(ENOMEM); return NULL; }
    // A block that is larger than requested has to be zero behind the requested size
    if (FA_UNLIKELY(size == 0)) { size = 1; zero = 1; }
    int bclass = pick_base_class(size);
    if (FA_UNLIKELY(bclass < 0)) {
        return large_span_alloc(size, 16, zero);
    }
    uint16_t aid = lookup_or_promote_arena(bclass, caller);
    return arena_alloc(aid, size, zero);
}

FA_NOINLINE
static void *dispatch_aligned_alloc(size_t align, size_t size, int zero, uintptr_t caller) {
    ensure_init();
    fa_claim_main_thread();
    if (FA_UNLIKELY(align == 0 || (align & (align - 1ULL)) != 0 || align > (1ULL << 30))) {
        fa_set_errno(EINVAL);
        return NULL;
    }
    if (FA_UNLIKELY(size > (1ULL << 46))) { fa_set_errno(ENOMEM); return NULL; }
    if (FA_UNLIKELY(size == 0)) { size = 1; zero = 1; }
    if (align <= 16ULL) {
        if (align > 8ULL && size <= 8ULL) { size = 16ULL; zero = 1; }
        return dispatch_alloc(size, zero, caller);
    }
    if (align <= 64ULL && size <= 32832ULL) {
        size_t rsz = (size + align - 1ULL) & ~(align - 1ULL);
        int bclass = pick_base_class(rsz);
        while (bclass >= 0 && (uint32_t)bclass < num_classes) {
            if ((class_slots[bclass] & (align - 1ULL)) == 0) {
                uint16_t aid = lookup_or_promote_arena(bclass, caller);
                return arena_alloc(aid, size, zero);
            }
            bclass++;
        }
    }
    if (align > 64ULL && align <= 32768ULL && size <= 32768ULL) {
        size_t req = (size > align) ? size : align;
        uint32_t lg = 64U - fa_clz64(req - 1ULL);
        return arena_alloc((uint16_t)(first_aligned_arena + lg - 7U), size, zero);
    }
    return large_span_alloc(size, align, zero);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm) {
    uint16_t aid = fa_atomic_load_u16(&pm->arena_id);
    if (FA_UNLIKELY(aid >= MAX_ARENAS)) abort();
    Arena *a      = &arenas[aid];
    int recycle   = 0;
    uint32_t spages = 0;

    if (!fa_lock(&a->lock)) return;
    uint8_t pkind = fa_atomic_load_u8(&page_metas[pidx].kind);
    if (FA_UNLIKELY((pkind != KIND_SLAB_HEAD && pkind != KIND_SLAB_TAIL) ||
                    page_metas[pidx].head_page != head ||
                    fa_atomic_load_u8(&pm->kind) != KIND_SLAB_HEAD ||
                    pm->arena_id != aid)) {
        fa_unlock(&a->lock);
        abort();
    }
    spages = pm->slab_pages;
    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (FA_UNLIKELY(off < slab_data_off)) {
        fa_unlock(&a->lock);
        abort();
    }
    uintptr_t coff = off - slab_data_off;
    uint32_t slot  = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
    if (FA_UNLIKELY(slot >= pm->num_slots || (size_t)slot * a->slot_size != coff)) {
        fa_unlock(&a->lock);
        abort();
    }
    uint32_t w     = slot >> 6;
    uint32_t b     = slot & 63U;
    uint64_t mask  = 1ULL << b;
    uint64_t word  = pm->bm[w];
    if (FA_UNLIKELY((word & mask) != 0)) {
        fa_unlock(&a->lock);
        abort();
    }
    fa_atomic_store_u64(&pm->bm[w], word | mask);
    if (w < pm->hint_word) pm->hint_word = (uint16_t)w;
    uint32_t fc = ++pm->free_count;
    // A full slab is not in the heap, and arena_heap_reserve made room for every slab.
    if (pm->heap_pos == 0xFFFFFFFFU) {
        arena_heap_push(a, head);
    }
    // An empty slab restarts at slot 0, and a recycled one must not stay the cursor
    if (fc == pm->num_slots && a->cur_pidx == head) a->cur_pidx = 0xFFFFFFFFU;
    int can_recycle_last = cfg_full_recycle && !a->is_nursery && pm->num_slots >= 32U &&
                           (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages);
    if (fc == pm->num_slots && (a->avail_len > 1U || can_recycle_last)) {
        arena_heap_remove(a, head);
        uint32_t lp = a->live_pages - spages;
        fa_atomic_store_u32(&a->live_pages, lp);
        if (--a->slabs == 0) a->slabs_minted = 0;
        uint64_t *old_bm = pm->bm;
        fa_atomic_store_u64((volatile uint64_t *)&pm->bm, 0);
        meta_free(old_bm, (size_t)((pm->num_slots + 63U) >> 6) * sizeof(uint64_t));
        for (uint32_t k = 0; k < spages; k++) {
            fa_atomic_store_u8(&page_metas[head + k].kind, KIND_FREE);
        }
        recycle = 1;
    }
    fa_unlock(&a->lock);

    if (recycle) {
        pool_free_pages(head, spages);
    }
}

// Keeps a block of a worker in its magazine, returns 0 when there is no room.
// Not inlined, the main thread frees with less register saving that way.
FA_NOINLINE static int wtls_free(void *p, uintptr_t off, uint32_t head, PageMeta *pm) {
    if (FA_UNLIKELY(fa_atomic_load_u8(&pm->kind) != KIND_SLAB_HEAD)) abort();
    uint16_t aid = fa_atomic_load_u16(&pm->arena_id);
    if (FA_UNLIKELY(aid >= MAX_ARENAS)) abort();
    uint32_t ssz = arenas[aid].slot_size;
    if (ssz > 8256U) return 0;
    WtlsCache *wc = wtls_get_or_init();
    if (FA_UNLIKELY(wc == NULL)) return 0;

    uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
    if (FA_UNLIKELY(off < slab_data_off)) abort();
    uintptr_t coff = off - slab_data_off;
    uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
    if (FA_UNLIKELY(slot >= pm->num_slots || (size_t)slot * ssz != coff)) abort();
    // Another thread freed this slot already, two owners would get it
    uint64_t *bm = (uint64_t *)(uintptr_t)fa_atomic_load_u64((volatile uint64_t *)&pm->bm);
    if (FA_UNLIKELY(!bm || (fa_atomic_load_u64(&bm[slot >> 6]) & (1ULL << (slot & 63U))) != 0)) abort();

    WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
    if (bk->count == 0) {
        bk->arena_id = aid;
        bk->ptrs[0]  = p;
        bk->count    = 1;
        return 1;
    }
    if (bk->arena_id != aid) return 0;
    for (uint16_t j = 0; j < bk->count; j++) {
        if (FA_UNLIKELY(bk->ptrs[j] == p)) abort();
    }
    if (bk->count >= WTLS_DEPTH) return 0;
    bk->ptrs[bk->count++] = p;
    return 1;
}

// Returns 1 if `p` belonged to factorio_alloc and was freed; 0 if `p` belongs to Windows/CRT heap
FA_INLINE int try_dispatch_free(void *p) {
    if (!p) return 1;
    uint64_t psz = fa_atomic_load_u64(&pool_size);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (FA_LIKELY(off < (uintptr_t)psz)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = fa_atomic_load_u8(&page_metas[pidx].kind);

        if (FA_LIKELY(pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL)) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (FA_UNLIKELY(cfg_wtls && !tls_is_main) && wtls_free(p, off, head, pm)) return 1;
            arena_free_direct(off, pidx, head, pm);
            return 1;
        }

        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (FA_UNLIKELY(off != expected_off)) abort();
            pool_free_large(pidx);
            return 1;
        }
        abort();
    }
    return os_fallback_free(p);
}

// Returns 1 if `p` belongs to factorio_alloc (writing usable size to *out_sz); 0 otherwise
FA_INLINE int try_query_usable_size(const void *p, size_t *out_sz) {
    if (!p) {
        *out_sz = 0;
        return 1;
    }
    uint64_t psz = fa_atomic_load_u64(&pool_size);
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
    if (FA_LIKELY(off < (uintptr_t)psz)) {
        uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
        uint8_t pkind = fa_atomic_load_u8(&page_metas[pidx].kind);
        if (pkind == KIND_SLAB_HEAD || pkind == KIND_SLAB_TAIL) {
            uint32_t head = page_metas[pidx].head_page;
            PageMeta *pm  = &page_metas[head];
            if (fa_atomic_load_u8(&pm->kind) != KIND_SLAB_HEAD) { *out_sz = 0; return 1; }
            uint16_t aid = fa_atomic_load_u16(&pm->arena_id);
            if (aid >= MAX_ARENAS) { *out_sz = 0; return 1; }
            uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
            if (off < slab_data_off) { *out_sz = 0; return 1; }
            uintptr_t coff = off - slab_data_off;
            Arena *a = &arenas[aid];
            uint32_t slot = (uint32_t)(((uint64_t)coff * a->magic_mul) >> 40);
            if (slot >= pm->num_slots || (size_t)slot * a->slot_size != coff) { *out_sz = 0; return 1; }
            uint64_t *bm = (uint64_t *)(uintptr_t)fa_atomic_load_u64((volatile uint64_t *)&pm->bm);
            if (bm && (fa_atomic_load_u64(&bm[slot >> 6]) & (1ULL << (slot & 63U))) != 0) {
                *out_sz = 0;
                return 1;
            }
            *out_sz = a->slot_size;
            return 1;
        }
        if (pkind == KIND_LARGE_HEAD) {
            PageMeta *pm = &page_metas[pidx];
            uintptr_t expected_off = ((uintptr_t)pidx << PAGE_SHIFT) + pm->base_bias;
            if (off != expected_off) { *out_sz = 0; return 1; }
            *out_sz = ((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias;
            return 1;
        }
        *out_sz = 0;
        return 1;
    }
    int found = 0;
    size_t u = os_fallback_usable((void *)(uintptr_t)p, &found);
    if (found) {
        *out_sz = u;
        return 1;
    }
    return 0;
}

// Shrinks a block to size bytes and zeroes the rest of it. Returns 0 when a smaller
// block should replace it, only for blocks that may move and use less than half.
static int shrink_in_place(void *p, size_t size, size_t cap, int may_move) {
    if (size < cap / 2U) {
        uintptr_t off = (uintptr_t)p - (uintptr_t)pool_base;
        if (off >= (uintptr_t)fa_atomic_load_u64(&pool_size)) {
            cap = os_fallback_shrink(p, size, cap);
        } else {
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            int bclass = pick_base_class(size);
            if (fa_atomic_load_u8(&page_metas[pidx].kind) == KIND_LARGE_HEAD) {
                if (may_move && bclass >= 0) return 0;
                cap = pool_shrink_large(pidx, size);
            } else if (may_move) {
                // Slots of the aligned arenas stay, a new block would lose the alignment
                const Arena *a = &arenas[page_metas[page_metas[pidx].head_page].arena_id];
                if (a->base_class != 0xFF && class_slots[bclass] < cap) return 0;
            }
        }
    }
    memset((uint8_t *)p + size, 0, cap - size);
    return 1;
}

// Moves a block of cap bytes to np and frees it. Without np a smaller size keeps the block.
static void *move_block(void *p, size_t cap, void *np, size_t size, int zero) {
    if (FA_UNLIKELY(!np)) {
        if (size > cap) return NULL;
        (void)shrink_in_place(p, size, cap, 0);
        return p;
    }
    memcpy(np, p, (size < cap) ? size : cap);
    if (zero && size > cap) memset((uint8_t *)np + cap, 0, size - cap);
    (void)try_dispatch_free(p);
    return np;
}

#ifdef FA_TESTING
static uint16_t fa_test_locked_arenas;
static void fa_lock_all(void) {
    fa_lock(&pc_lock);
    uint16_t n = fa_atomic_load_u16(&next_arena);
    fa_test_locked_arenas = n;
    for (uint16_t i = 0; i < n; i++) {
        fa_lock(&arenas[i].lock);
    }
    fa_lock(&huge_lock);
    fa_lock(&pool_lock);
    fa_lock(&meta_lock);
    fa_lock(&os_lock);
}
static void fa_unlock_all(void) {
    fa_unlock(&os_lock);
    fa_unlock(&meta_lock);
    fa_unlock(&pool_lock);
    fa_unlock(&huge_lock);
    for (uint16_t i = fa_test_locked_arenas; i > 0; i--) {
        fa_unlock(&arenas[i - 1U].lock);
    }
    fa_unlock(&pc_lock);
}
#endif
