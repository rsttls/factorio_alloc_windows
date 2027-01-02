#include <math.h>
// Exercise the same entry points that the game calls, with a synthetic layout.
#define OPT_CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

typedef struct {
    double buf, capacity;
    uint8_t pad[32];
} TestSource;

typedef struct {
    TestSource *beg, *end;
    double drain, limit, total;
    uint8_t applied, variable, priority;
    void **subs, **subs_end;
} TestGroup;

static float *__cdecl test_add_energy(void *stats, const void *id) {
    (void)id;
    return (float *)stats;
}

static int test_energy(void) {
    fa_en.drain_applied_off = offsetof(TestGroup, applied);
    fa_en.drain_off = offsetof(TestGroup, drain);
    fa_en.var_buf_off = offsetof(TestGroup, variable);
    fa_en.limit_off = offsetof(TestGroup, limit);
    fa_en.sources_beg_off = offsetof(TestGroup, beg);
    fa_en.sources_end_off = offsetof(TestGroup, end);
    fa_en.demand_total_off = offsetof(TestGroup, total);
    fa_en.stats_add_fn = (uintptr_t)test_add_energy;
    TestSource src[7] = {0};
    TestGroup g = {0};
    g.beg = src;
    g.end = src + 7;
    EnSparseCtx *ctx = en_sp_get_ctx();
    OPT_CHECK(ctx);
    ctx->depth = 1;
    cfg_en_sparse_thresh = 100;
    cfg_en_sparse = 1;
    en_sparse_active = 1;
    en_getdemand_fn gd[] = {fa_esg_gd_m1, fa_esg_gd_m2, fa_esg_gd_m3, fa_esg_gd_sp_pf, fa_esg_gd_sp_nopf};
    en_usedemand_fn ud[] = {fa_esg_ud_m1, fa_esg_ud_m2, fa_esg_ud_m3, fa_esg_ud_sp_pf, fa_esg_ud_sp_nopf};
    for (unsigned k = 0; k < sizeof(gd) / sizeof(*gd); k++) {
        for (int limited = 0; limited < 2; limited++) {
            g.limit = limited ? 7.0 : DBL_MAX;
            float stats = 0;
            for (int i = 0; i < 7; i++) {
                src[i].buf = 1;
                src[i].capacity = limited ? 10 : 8;
            }
            OPT_CHECK(gd[k](&g) == 49.0);
            ud[k](&g, 0.1, &stats);
            for (int i = 0; i < 7; i++) OPT_CHECK(src[i].buf == 1.7000000000000002);
            OPT_CHECK(g.total == -1 && stats == 4.9f && !ctx->pending_live);
        }
        // Win64 useDemand compares epsilon >= factor (unordered continues).
        // Exercise four SIMD lanes plus a scalar tail. A NaN capacity is
        // the first operand of the final MINSD, so the finite sum wins.
        g.limit = 7;
        g.applied = 0;
        for (int i = 0; i < 7; ++i) {
            src[i].buf = 1;
            src[i].capacity = NAN;
        }
        float edge = 0;
        OPT_CHECK(gd[k](&g) == 49);
        ud[k](&g, 1e-9, &edge);
        OPT_CHECK(!g.applied && g.total == 49 && edge == 0);
        ud[k](&g, 1, &edge);
        for (int i = 0; i < 7; ++i) OPT_CHECK(src[i].buf == 8);
        for (int i = 0; i < 7; ++i) src[i].capacity = 10;
        g.applied = 0;
        OPT_CHECK(gd[k](&g) == 14);
        ud[k](&g, NAN, &edge);
        OPT_CHECK(g.applied && g.total == -1 && isnan(edge));
        for (int i = 0; i < 7; ++i) {
            OPT_CHECK(isnan(src[i].buf));
            src[i].buf = 1.7000000000000002;
        }
        g.limit = -0.0;
        g.drain = 1;
        g.applied = 0;
        float stats = 0;
        OPT_CHECK(gd[k](&g) == 0.0);
        ud[k](&g, 1, &stats);
        OPT_CHECK(!g.applied && g.total == -1 && src[0].buf == 1.7000000000000002);
        g.limit = DBL_MAX;
        g.drain = 0;
        src[0].buf = -0.0;
        src[0].capacity = 0;
        gd[k](&g);
        ud[k](&g, 1, &stats);
        OPT_CHECK(memcmp(&src[0].buf, &src[0].capacity, 8) == 0);
    }

    // A worker logged a change but the manager has no space left to retain it.
    EnWinPool *pool = VirtualAlloc(NULL, sizeof(*pool), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    OPT_CHECK(pool);
    src[0].capacity = 9;
    OPT_CHECK(en_win_fill_desc(&g, pool->descs));
    uint32_t log[2];
    pool->owner_log_buf = log;
    fa_esg_gd_scan_pure(pool->descs, log, 1, 1, pool->results);
    OPT_CHECK(pool->results[0].nchanged == 1);
    double sum = 0;
    g.limit = 1;
    OPT_CHECK(!en_win_commit_item(ctx, pool, 0, &sum));
    g.limit = DBL_MAX;
    uint32_t saved = ctx->log_cap;
    ctx->log_len = ctx->log_cap = EN_SP_MAX_LOG_CAP;
    OPT_CHECK(en_win_commit_item(ctx, pool, 0, &sum));
    ctx->log_cap = saved;
    ctx->log_len = 0;
    float stats = 0;
    fa_esg_ud_sp_pf(&g, 1, &stats);
    OPT_CHECK(src[0].buf == 9 && !ctx->pending_live);
    VirtualFree(pool, 0, MEM_RELEASE);
    ctx->depth = 0;
    return 0;
}

typedef struct {
    void *next;
    void **groups, **end;
} TestSub;
typedef struct { void *next, *subs; } TestNet;
typedef struct { void *nets; uint8_t busy; } TestMgr;

static int manager_error;
static void __cdecl test_manager(void *mgr, uint32_t tick) {
    TestNet *net = ((TestMgr *)mgr)->nets;
    TestSub *sub = net->subs;
    for (unsigned i = 0; i < 4; i++) {
        TestGroup *g = *sub->groups;
        double expected = (double)(i + 1) * 4;
        if (fa_esg_gd_sp_pf(g) != expected || g->total != expected) manager_error = __LINE__;
        sub = sub->next;
    }
    if (tick || tls_en_sp_ctx->win_cur_mgr != mgr) manager_error = __LINE__;
}

static DWORD WINAPI test_ctx_thread(void *arg) {
    EnSparseCtx *ctx = en_sp_get_ctx();
    if (!ctx) return 1;
    *(void **)arg = ctx->log_buf;
    return 0;
}

static int test_workers(void) {
    void *mapping = NULL;
    HANDLE thread = CreateThread(NULL, 0, test_ctx_thread, &mapping, 0, NULL);
    OPT_CHECK(thread && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    MEMORY_BASIC_INFORMATION mbi;
    OPT_CHECK(mapping && VirtualQuery(mapping, &mbi, sizeof(mbi)) && mbi.State == MEM_FREE);

    TestSource src[4][4] = {0};
    TestGroup g[4] = {0};
    TestSub sub[4] = {0};
    void *groups[4], *subs[4];
    TestNet net = {0};
    TestMgr mgr = {0};
    mgr.nets = &net;
    net.next = &mgr.nets;
    net.subs = sub;
    for (int i = 0; i < 4; i++) {
        groups[i] = &g[i];
        subs[i] = &sub[i];
        sub[i].next = i == 3 ? (void *)&net.subs : (void *)&sub[i+1];
        sub[i].groups = groups + i;
        sub[i].end = groups + i + 1;
        g[i].subs = subs + i;
        g[i].subs_end = subs + i + 1;
        g[i].beg = src[i];
        g[i].end = src[i] + 4;
        g[i].limit = DBL_MAX;
        for (int j = 0; j < 4; j++) src[i][j].capacity = i + 1;
    }
    fa_en.mgr_busy_off = offsetof(TestMgr, busy);
    fa_en.net_subs_off = offsetof(TestNet, subs);
    fa_en.sub_grps_beg_off = offsetof(TestSub, groups);
    fa_en.sub_grps_end_off = offsetof(TestSub, end);
    fa_en.grp_subs_beg_off = offsetof(TestGroup, subs);
    fa_en.grp_subs_end_off = offsetof(TestGroup, subs_end);
    fa_en.grp_prio_off = offsetof(TestGroup, priority);
    fa_en.prio_gd_mask = 1;
    fa_en.win_valid = en_window_par_active = 1;
    cfg_en_window_min = 1;
    en_orig_enm_upd = test_manager;

    for (int mode = 1; mode <= 5; mode++) {
        cfg_en_window = mode;
        uint64_t before = par_stat_dispatches;
        uint64_t checked = par_stat_checked;
        en_upd_running = &mgr;
        fa_enm_update_wrap(&mgr, 1);
        OPT_CHECK(!manager_error && !en_win_pool && en_upd_running == &mgr);
        en_upd_running = NULL;
        for (int i = 0; i < 20; i++) fa_enm_update_wrap(&mgr, 0);
        OPT_CHECK(!manager_error && !en_upd_running && !par_stat_desync && !par_stat_mismatch);
        OPT_CHECK(par_stat_dispatches == before + (mode == 2 ? 0 : 20));
        if (mode == 2 || mode == 3) OPT_CHECK(par_stat_checked == checked + 80);
        OPT_CHECK(en_win_pool && en_win_pool->n_helpers == (mode == 2 ? 0 : en_win_mode_helpers(mode)));
        fa_en_window_shutdown();
        OPT_CHECK(!en_win_pool);
    }
    return 0;
}

static int test_patches(void) {
    uint8_t *page = VirtualAlloc(NULL, 8192, MEM_RESERVE, PAGE_NOACCESS);
    OPT_CHECK(page && VirtualAlloc(page, 4096, MEM_COMMIT, PAGE_READWRITE));
    memset(page, 0x90, 32);
    page[0] = 0xeb;
    page[1] = 0;
    OPT_CHECK(!fa_build_trampoline((uintptr_t)page, 32));
    page[0] = page[1] = 0x90;
    OPT_CHECK(fa_seal_code(page, 4096));
    FaPatch patches[2];
    patches[0] = fa_jump_patch((uintptr_t)page, (uintptr_t)page + 32);
    patches[1] = fa_jump_patch((uintptr_t)page + 4096, (uintptr_t)page + 32);
    OPT_CHECK(!fa_apply_patches(patches, 2) && page[0] == 0x90);
    MEMORY_BASIC_INFORMATION mbi;
    OPT_CHECK(VirtualQuery(page, &mbi, sizeof(mbi)) && mbi.Protect == PAGE_EXECUTE_READ);
    patches[1].addr = (uintptr_t)page + 4;
    OPT_CHECK(!fa_apply_patches(patches, 2) && page[0] == 0x90);
    patches[1].addr = (uintptr_t)page + 16;
    OPT_CHECK(fa_apply_patches(patches, 2) && page[0] == 0xff && page[16] == 0xff);
    OPT_CHECK(VirtualQuery(page, &mbi, sizeof(mbi)) && mbi.Protect == PAGE_EXECUTE_READ);
    VirtualFree(page, 0, MEM_RELEASE);
    return 0;
}

static int test_priority_table(void) {
    // Synthetic movzx/cmp/ja, image-relative table, add and indirect jump.
    uint8_t bytes[128] = {
        0x0f,0xb6,0x41,0x60, 0x83,0xf8,8, 0x0f,0x87,0x40,0,0,0,
        0x48,0x8d,0x0d,0xec,0xff,0xff,0xff, 0x44,0x8b,0x84,0x81,64,0,0,0,
        0x4c,0x03,0xc1, 0x41,0xff,0xe0
    };
    uintptr_t base = exe_base, start = exe_x_start[0], end = exe_x_end[0];
    int count = exe_x_count;
    exe_base = exe_x_start[0] = (uintptr_t)bytes;
    exe_x_count = 1;
    exe_x_end[0] = exe_base + sizeof(bytes);
    uint32_t off, max;
    OPT_CHECK(fa_priority_table(bytes, sizeof(bytes), 8, &off, &max) == exe_base + 64);
    OPT_CHECK(off == 0x60 && max == 8);
    for (size_t n = 0; n < 34; n++) OPT_CHECK(!fa_priority_table(bytes, n, 8, &off, &max));
    bytes[33] = 0xe1;
    OPT_CHECK(!fa_priority_table(bytes, sizeof(bytes), 8, &off, &max));
    bytes[33] = 0xe0;
    bytes[24] = 96;
    OPT_CHECK(!fa_priority_table(bytes, sizeof(bytes), 8, &off, &max));
    exe_x_count = count;
    exe_base = base;
    exe_x_start[0] = start;
    exe_x_end[0] = end;
    return 0;
}

static int test_radar(void) {
    typedef struct {
        FaChartCol *cols;
        int32_t lo, hi;
        uint64_t *beg, *end;
    } TestChart;
    uint64_t bits[8] = {0}, times[9] = {0};
    const uint64_t *entries[9];
    FaChartCol cols[3];
    for (int i = 0; i < 9; i++) entries[i] = &times[i];
    for (int i = 0; i < 3; i++) {
        cols[i].entries = entries + 3*i;
        cols[i].y_lo = -3;
        cols[i].y_hi = 0;
    }
    TestChart chart = {cols, -3, 0, bits + 1, bits};
    uint32_t dims[2] = {512,512};
    void *surf = dims, *radar = &surf;
    fa_radar_scan.mgs_h_off = 4;
    fa_radar_scan.chart_cols_off = offsetof(TestChart, cols);
    fa_radar_scan.chart_xlo_off = offsetof(TestChart, lo);
    fa_radar_scan.chart_xhi_off = offsetof(TestChart, hi);
    fa_radar_scan.chart_req_beg_off = offsetof(TestChart, beg);
    fa_radar_scan.chart_req_end_off = offsetof(TestChart, end);
    fa_rscan_init_tables();
    uint64_t center = fa_rscan_pack_pos(-2, -2);
    FaRadarScanResult out;
    for (int i = 0; i < 4; i++) {
        void (__cdecl *scan)(const uint8_t *, const uint8_t *, uint64_t, int32_t, FaRadarScanResult *) =
            i == 0 ? fa_rscan_ordered_live : i == 1 ? fa_rscan_ordered_pf_live :
            i == 2 ? fa_rscan_columns_live : fa_rscan_columns_pf_live;
        chart.beg = bits + 1;
        chart.end = bits;
        scan((const uint8_t *)&chart, (const uint8_t *)&radar, center, 1, &out);
        OPT_CHECK(out.kind == 2);
        chart.beg = bits;
        chart.end = bits + 8;
        entries[0] = &times[0];
        bits[0] = 0;
        scan((const uint8_t *)&chart, (const uint8_t *)&radar, center, 1, &out);
        OPT_CHECK(out.kind == 0 && out.pos == center);
        entries[0] = NULL;
        scan((const uint8_t *)&chart, (const uint8_t *)&radar, center, 1, &out);
        OPT_CHECK(out.kind == 1 && out.pos == fa_rscan_pack_pos(-3, -3));
        bits[0] = 1ULL << 51; // zigzag(-3) = 5, interleave(5, 5) = 51
        scan((const uint8_t *)&chart, (const uint8_t *)&radar, center, 1, &out);
        OPT_CHECK(out.kind == 0 && out.pos == center);
    }
    return 0;
}

static void **test_iterator;
static void *test_sentinel, *test_receiver;

static void __cdecl test_update(void *receiver) {
    test_receiver = receiver;
    *test_iterator = test_sentinel;
}

static int test_entities(void) {
    // Deactivation during an update can unlink the next entity.
    static uint8_t nodes[2][640];
    static void *head, *iter;
    head = nodes[0] + 0xb8;
    test_iterator = &iter;
    test_sentinel = &head;
    *(void **)head = nodes[1] + 0xb8;
    *(void **)(nodes[1] + 0xb8) = &head;
    OPT_CHECK(eol_simple_impl(&head, &iter, test_update, EOL_IDX_LAB, 0xb8, 1) == 1);
    OPT_CHECK(test_receiver == nodes[0] + 0xb0 && iter == &head);

    uintptr_t saved = fa_eol_syms.inserter_upd;
    fa_eol_syms.inserter_upd = (uintptr_t)test_update;
    OPT_CHECK(fa_eol_inserter_window(&head, &iter) == 1);
    OPT_CHECK(test_receiver == nodes[0] + 0xb0 && iter == &head);
    fa_eol_syms.inserter_upd = saved;

    // Refuse a valid-looking Lab header without the inlined update logic.
    uint8_t code[128] = {
        0x48,0x8b,0x06,0x45,0x33,0xff,0x49,0x89,0x06,0x41,0x8b,0xef,0x48,0x3b,0xc6,0x0f,0x84,
        64,0,0,0
    };
    FaEolInfo info = {0};
    FaEolSyms syms = {0};
    FaEolBridge bridges[EOL_NUM_BRIDGES];
    info.addr = info.lab_helper_addr = (uintptr_t)code;
    info.func_len = info.lab_helper_len = sizeof(code);
    OPT_CHECK(!fa_eol_find_bridges(&info, &syms, bridges));
    return 0;
}

static void *eol_frames[32];
static USHORT eol_nframes;

static void __cdecl test_trace_update(void *receiver) {
    (void)receiver;
    *test_iterator = test_sentinel;
    // Unwind as an exception does, CaptureStackBackTrace stops at code registered at runtime
    CONTEXT c;
    RtlCaptureContext(&c);
    for (eol_nframes = 0; eol_nframes < 32 && c.Rip; ) {
        DWORD64 base, frame;
        void *data;
        RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        if (!rf) break;
        eol_frames[eol_nframes++] = (void *)(uintptr_t)c.Rip;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, rf, &c, &data, &frame, NULL);
    }
}

static uint32_t __cdecl test_trace_loop(void *head, void **iter) {
    return eol_simple_impl(head, iter, test_trace_update, EOL_IDX_LAB, 0xb8, 0);
}

// An exception thrown by an update leaves through the function which had the loop
static int test_eol_unwind(void) {
    static const uint8_t enter[] = {
        0x53, 0x56, 0x57, 0x55, 0x41,0x54, 0x41,0x55, 0x41,0x56, 0x41,0x57, // push rbx rsi rdi rbp r12-r15
        0x48,0x83,0xec,0x38,                                                // sub rsp, 0x38
        0x0f,0x29,0x74,0x24,0x20,                                           // movaps [rsp+0x20], xmm6
        0x48,0x89,0xcb, 0x48,0x89,0xce, 0x49,0x89,0xd4, 0x49,0x89,0xd6      // rbx = rsi = rcx, r12 = r14 = rdx
    };
    static const uint8_t leave[] = {
        0x0f,0x28,0x74,0x24,0x20, 0x48,0x83,0xc4,0x38,
        0x41,0x5f, 0x41,0x5e, 0x41,0x5d, 0x41,0x5c, 0x5d, 0x5f, 0x5e, 0x5b, 0xc3
    };
    static const uint8_t count[3][3] = {{0x89,0xf8,0x90}, {0x89,0xe8,0x90}, {0x44,0x89,0xe8}}; // mov eax, edi / ebp / r13d
    static const uint8_t unwind[] = {
        1, 16, 9, 0,
        16,0x62, 12,0xf0, 10,0xe0, 8,0xd0, 6,0xc0, 4,0x50, 3,0x70, 2,0x60, 1,0x30, 0,0 // sub rsp, then the pushes
    };
    enum { LOOP = 0x40, EXIT = LOOP + 0x40, UNWIND = 0x100, TABLE = 0x180 };
    static uint8_t node[640];
    static void *head, *iter;
    for (unsigned kind = 0; kind < 3; kind++) {
        uint8_t *page = fa_alloc_exec_page((uintptr_t)test_trace_loop, 4096);
        OPT_CHECK(page);
        memset(page, 0x90, UNWIND);
        memcpy(page, enter, sizeof(enter));
        memset(page + LOOP, 0xcc, EXIT - LOOP);
        memcpy(page + EXIT, count[kind], 3);
        memcpy(page + EXIT + 3, leave, sizeof(leave));
        memcpy(page + UNWIND, unwind, sizeof(unwind));
        RUNTIME_FUNCTION *rf = (RUNTIME_FUNCTION *)(void *)(page + TABLE);
        rf->BeginAddress = 0;
        rf->EndAddress = EXIT + 3 + sizeof(leave);
        rf->UnwindData = UNWIND;
        FaEolBridge bridge = {(uintptr_t)page + LOOP, (uintptr_t)page + EXIT, 1, (uint8_t)kind};
        FaPatch patch;
        OPT_CHECK(eol_bridge_patch(&bridge, (uintptr_t)test_trace_loop, &patch));
        OPT_CHECK(fa_apply_patches(&patch, 1) && fa_seal_code(page, 4096));
        OPT_CHECK(RtlAddFunctionTable(rf, 1, (DWORD64)(uintptr_t)page));

        head = node + 0xb8;
        *(void **)head = &head;
        test_iterator = &iter;
        test_sentinel = &head;
        eol_nframes = 0;
        uint32_t n = ((uint32_t (__cdecl *)(void *, void **))(uintptr_t)page)(&head, &iter);
        OPT_CHECK(n == 1 && iter == &head);
        void *module, *frame;
        OPT_CHECK(RtlPcToFileHeader((void *)(uintptr_t)test_trace_loop, &module));
        USHORT i = 0;
        while (i < eol_nframes && (uintptr_t)eol_frames[i] - (uintptr_t)page >= 4096) i++;
        // The frame of the loop, then its caller in this library again
        OPT_CHECK(i + 1 < eol_nframes && (uintptr_t)eol_frames[i] - (uintptr_t)page < EXIT);
        OPT_CHECK(RtlPcToFileHeader(eol_frames[i + 1], &frame) && frame == module);
        RtlDeleteFunctionTable(rf);
        VirtualFree(page, 0, MEM_RELEASE);

        bridge.exit_addr = bridge.entry_addr + patch.size - 1;
        OPT_CHECK(!eol_bridge_patch(&bridge, (uintptr_t)test_trace_loop, &patch));
    }
    return 0;
}

typedef struct {
    uintptr_t *vt;
    uint32_t   id;
} TestSplitItem;

static uint32_t test_split_order[64];
static uint32_t test_split_count;
static uint32_t test_split_finish_count;
static uint8_t  test_split_mt[64];

static void WINAPI test_split_item_cb(void *item, uint64_t tick, void *out) {
    if (tick == 42ULL && out == test_split_mt && test_split_count < 64U) {
        test_split_order[test_split_count++] = ((const TestSplitItem *)item)->id;
    }
}

static void WINAPI test_split_finish_cb(void *out, size_t start) {
    (void)start;
    if (out == test_split_mt) test_split_finish_count++;
}

static int test_cb_skip(void) {
    uintptr_t saved_exe_base = exe_base;
    static uint8_t b[1024], net[64], proto[2048], ent[256], es[64];
    static uintptr_t vtable[10];
    static const uint32_t generic_vts[8] = {
        0x203c6c0U, 0x220af28U, 0x224c2a8U, 0x204e608U,
        0x21e2360U, 0x22544c0U, 0x213c3f8U, 0x225e158U
    };
    // Only the updates call GenericOnOffControlBehavior::setOnOffState. A mark in it
    // rebuilt the table in every tick of a large base
    for (size_t i = 0; i < sizeof(cb_edit_sites) / sizeof(cb_edit_sites[0]); i++) {
        OPT_CHECK(cb_edit_sites[i].standalone < 0x028bd20 || cb_edit_sites[i].standalone >= 0x028be00);
        OPT_CHECK(cb_edit_sites[i].steam < 0x02867a0 || cb_edit_sites[i].steam >= 0x0286880);
    }
    exe_base = 0;
    cb_skip_init_classes_2128();
    fa_cb_skip.elec_es_vtable = (uintptr_t)vtable;
    fa_cb_skip.void_es_vtable = (uintptr_t)(vtable + 1);
    memset(b, 0, sizeof(b));
    b[0x11] = b[0x29] = b[0x1c0] = 1;
    *(void **)(b + 0xb8) = net;
    *(void **)(b + 0x98) = net;
    b[0x201] = 1;
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t *p = b + 0x208;
        int kind = -1, recent = 0;
        const uint8_t *rn = NULL, *gn = NULL;
        uint64_t last = 0;
        *(uintptr_t *)p = generic_vts[i];
        OPT_CHECK(cb_skip_classify_item(p, 10, &kind, &rn, &gn, NULL, NULL, &recent, &last, NULL));
        OPT_CHECK(rn == net && gn == NULL);
        b[0x1e0] = 1;
        OPT_CHECK(!cb_skip_classify_item(p, 10, &kind, &rn, &gn, NULL, NULL, &recent, &last, NULL));
        b[0x1e0] = 0;
        *(uint64_t *)(b + 0x160) = 9;
        OPT_CHECK(!cb_skip_classify_item(p, 10, &kind, &rn, &gn, NULL, NULL, &recent, &last, NULL));
        *(uint64_t *)(b + 0x160) = 0;
    }
    {
        int kind = -1, recent = 0;
        const uint8_t *rn = NULL, *gn = NULL;
        uint64_t last = 0;
        *(uintptr_t *)(b + 0x168) = 0x206c2f8U; // DISP
        OPT_CHECK(cb_skip_classify_item(b + 0x168, 10, &kind, &rn, &gn, NULL, NULL, &recent, &last, NULL));
        *(uintptr_t *)(b + 0x178) = 0x2051298U; // LOGI
        OPT_CHECK(cb_skip_classify_item(b + 0x178, 10, &kind, &rn, &gn, NULL, NULL, &recent, &last, NULL));
        OPT_CHECK(!cb_skip_classify_item(b, 10, &kind, &rn, &gn, NULL, NULL, &recent, &last, NULL));
    }
    memset(b, 0, sizeof(b));
    *(void **)(b + 8) = ent;
    *(void **)(ent + 0x48) = proto;
    *(void **)(ent + 0xb8) = es;
    *(double *)(proto + 0x718) = 2;
    *(void **)es = vtable;
    *(double *)(es + 32) = 9;
    {
        int kind = -1, recent = 0;
        const uint8_t *rn = NULL, *gn = NULL;
        double *eptr = NULL, usage = 0.0;
        uint64_t last = 0;
        *(uintptr_t *)(b + 24) = 0x223a210U; // DEC
        OPT_CHECK(cb_skip_classify_item(b + 24, 10, &kind, &rn, &gn, &eptr, &usage, &recent, &last, NULL));
        OPT_CHECK(eptr == (double *)(es + 32) && usage == 2.0);
        *(uintptr_t *)(b + 24) = 0x21bafa8U; // ARI
        OPT_CHECK(cb_skip_classify_item(b + 24, 10, &kind, &rn, &gn, &eptr, &usage, &recent, &last, NULL));
        b[0x2d8] = 1;
        OPT_CHECK(!cb_skip_classify_item(b + 24, 10, &kind, &rn, &gn, &eptr, &usage, &recent, &last, NULL));
    }
    fa_2128 = FA_2128_STEAM;
    cb_skip_init_classes_2128();
    OPT_CHECK(fa_cb_skip.classes[CB_KIND_INS].sec_vtable == 0x2036d20U);
    OPT_CHECK(fa_cb_skip.classes[CB_KIND_DEC].sec_vtable == 0x223cdb8U);
    OPT_CHECK(fa_cb_skip.elec_es_vtable == 0x218f5d8U);
    OPT_CHECK(fa_cb_skip.void_es_vtable == 0x21bb348U);
    fa_2128 = FA_2128_NONE;

    // Exercise relaxed mode 1 (two-segment always + woken + parallel combinator drain)
    static uint8_t cbm[128], net_quiet[64], net_active[64];
    static uint8_t objs[72][1024], ents[72][256], protos[72][2048], ess[72][64];
    static void *items[72];
    memset(net_quiet, 0, sizeof(net_quiet));
    memset(net_active, 0, sizeof(net_active));
    net_active[0x28] = 1;
    exe_base = 0;
    cb_skip_init_classes_2128();
    fa_cb_skip.elec_es_vtable = (uintptr_t)vtable;
    fa_cb_skip.void_es_vtable = (uintptr_t)(vtable + 1);
    fa_cbm.begin_off = 0x10;
    fa_cbm.end_off   = 0x18;
    for (int i = 0; i < 72; ++i) {
        memset(objs[i], 0, sizeof(objs[i]));
        if (i < 16) {
            // Always items (invalid vtable)
            items[i] = objs[i];
            *(uintptr_t *)items[i] = 0x1234U;
        } else if (i < 40) {
            // Quiet single-wire Inserter
            uint8_t *o = objs[i];
            o[0x11] = o[0x29] = o[0x1c0] = o[0x201] = 1;
            *(void **)(o + 0x98) = net_quiet;
            *(void **)(o + 0xb8) = net_quiet;
            items[i] = o + 0x208;
            *(uintptr_t *)items[i] = 0x203c6c0U;
        } else if (i < 48) {
            // Active single-wire Inserter
            uint8_t *o = objs[i];
            o[0x11] = o[0x29] = o[0x1c0] = o[0x201] = 1;
            *(void **)(o + 0x98) = net_active;
            *(void **)(o + 0xb8) = net_active;
            items[i] = o + 0x208;
            *(uintptr_t *)items[i] = 0x203c6c0U;
        } else if (i < 52) {
            // Dual-wire Inserter (quiet red, active green)
            uint8_t *o = objs[i];
            o[0x11] = o[0x29] = o[0x2a] = o[0x1c0] = 1;
            o[0x201] = 1;
            *(void **)(o + 0x98)  = net_quiet;
            *(void **)(o + 0xb8)  = net_quiet;
            *(void **)(o + 0x120) = net_active;
            *(void **)(o + 0x140) = net_active;
            items[i] = o + 0x208;
            *(uintptr_t *)items[i] = 0x203c6c0U;
        } else if (i < 56) {
            // No-wire quiet Inserter
            uint8_t *o = objs[i];
            o[0x11] = 1;
            items[i] = o + 0x208;
            *(uintptr_t *)items[i] = 0x203c6c0U;
        } else if (i < 64) {
            // Quiet combinator (energy should be drained)
            uint8_t *o = objs[i];
            memset(ents[i], 0, sizeof(ents[i]));
            memset(protos[i], 0, sizeof(protos[i]));
            memset(ess[i], 0, sizeof(ess[i]));
            *(void **)(o + 8) = ents[i];
            *(void **)(ents[i] + 0x48) = protos[i];
            *(void **)(ents[i] + 0xb8) = ess[i];
            *(double *)(protos[i] + 0x718) = 2.0;
            *(void **)ess[i] = vtable;
            *(double *)(ess[i] + 32) = 10.0;
            o[0x31] = 1;
            *(void **)(o + 0xc0) = net_quiet;
            items[i] = o + 0x18;
            *(uintptr_t *)items[i] = 0x223a210U;
        } else {
            // Active combinator (energy must NOT be drained)
            uint8_t *o = objs[i];
            memset(ents[i], 0, sizeof(ents[i]));
            memset(protos[i], 0, sizeof(protos[i]));
            memset(ess[i], 0, sizeof(ess[i]));
            *(void **)(o + 8) = ents[i];
            *(void **)(ents[i] + 0x48) = protos[i];
            *(void **)(ents[i] + 0xb8) = ess[i];
            *(double *)(protos[i] + 0x718) = 2.0;
            *(void **)ess[i] = vtable;
            *(double *)(ess[i] + 32) = 10.0;
            o[0x31] = 1;
            *(void **)(o + 0xc0) = net_active;
            items[i] = o + 0x18;
            *(uintptr_t *)items[i] = 0x223a210U;
        }
    }
    *(void ***)(cbm + 0x10) = items;
    *(void ***)(cbm + 0x18) = items + 72;
    cb_skip.built = 0;
    cb_skip.last_tick = 0;
    int saved_prep = cfg_cb_prep;
    for (int prep = 1; prep <= 2; ++prep) {
        cfg_cb_prep = prep;
        cb_skip.built = 0;
        fa_cbm_prepare_core(cbm, 8, 3);
        OPT_CHECK(cb_skip.n_run == 36 && cb_skip.active_tick == 3);
        for (unsigned j = 1; j < cb_skip.n_run; ++j) {
            unsigned k = 0;
            while (k < 72 && items[k] != cb_skip.run_ptr[j - 1]) ++k;
            while (k < 72 && items[k] != cb_skip.run_ptr[j]) ++k;
            OPT_CHECK(k < 72);
        }
        fa_cbm_prepare_core(cbm, 9, 3);
        OPT_CHECK(cb_skip.stat_prep_ticks >= 2 && !cb_skip.stat_prep_mismatch &&
                  !cb_skip.stat_prep_fallback);
    }
    cfg_cb_prep = saved_prep;
    cb_skip.built = 0;
    fa_cbm_prepare_core(cbm, 10, 1);
    OPT_CHECK(cb_skip.active_tick == 1);
    OPT_CHECK(cb_skip.n_always == 16U);
    OPT_CHECK(cb_skip.n_nowire == 4U);
    OPT_CHECK(cb_skip.n_comb == 16U);
    OPT_CHECK(cb_skip.n_woken == 20U); // 8 active ins + 4 dual ins + 8 active comb
    cb_skip_drain_combinators();
    for (int i = 56; i < 64; ++i) OPT_CHECK(*(double *)(ess[i] + 32) == 8.0);
    for (int i = 64; i < 72; ++i) OPT_CHECK(*(double *)(ess[i] + 32) == 10.0);

    // Verify skip_mode == 1 single-loop split_buf across a batch boundary (20 always + 24 woken, batch 32)
    exe_base = saved_exe_base;
    {
        static uintptr_t split_vt[4];
        static TestSplitItem split_objs[44];
        static void *split_alw[20];
        static void *split_wok[24];
        static uint8_t mock_cbm[0x100];
        FaCbmInfo saved_cbm = fa_cbm;
        int saved_cb_active = cb_detour_active;
        int saved_skip_active = cb_skip_active;
        int saved_batch = cfg_cb_batch;
        int saved_d1 = cfg_cb_d1, saved_d2 = cfg_cb_d2, saved_d3 = cfg_cb_d3;
        void **saved_alw_ptr = cb_skip.always_items;
        void **saved_wok_ptr = cb_skip.woken_items;
        uint32_t saved_n_alw = cb_skip.n_always;
        uint32_t saved_n_wok = cb_skip.n_woken;
        uint32_t saved_n_comb = cb_skip.n_comb;
        int saved_act_tick = cb_skip.active_tick;

        memset(mock_cbm, 0, sizeof(mock_cbm));
        split_vt[0] = 0; // locator slot read by vt[-1]
        split_vt[1] = (uintptr_t)test_split_item_cb;
        split_vt[2] = (uintptr_t)test_split_item_cb;
        for (int i = 0; i < 44; ++i) {
            split_objs[i].vt = split_vt + 1;
            split_objs[i].id = (uint32_t)i;
            if (i < 20) split_alw[i] = &split_objs[i];
            else split_wok[i - 20] = &split_objs[i];
        }
        test_split_count = 0;
        test_split_finish_count = 0;

        fa_cbm.begin_off   = 0x10;
        fa_cbm.end_off     = 0x18;
        fa_cbm.tick_off    = 0x28;
        fa_cbm.mt_out_off  = 0x30;
        fa_cbm.mt_stride   = 0x40;
        fa_cbm.atomic_off  = 0x80;
        fa_cbm.vt_idx      = 1;
        fa_cbm.finish_addr = (uintptr_t)test_split_finish_cb;
        fa_cbm.goocb_valid = 0;
        *(uint64_t *)(mock_cbm + 0x28) = 42ULL;
        *(void **)(mock_cbm + 0x30)    = test_split_mt;
        *(uint64_t *)(mock_cbm + 0x80) = 0ULL;

        cb_skip.always_items = split_alw;
        cb_skip.woken_items  = split_wok;
        cb_skip.n_always     = 20U;
        cb_skip.n_woken      = 24U;
        cb_skip.n_comb       = 0U;
        cb_skip.active_tick  = 1;
        cb_skip_active       = 1;
        cfg_cb_batch         = 32;
        cfg_cb_d1            = 16;
        cfg_cb_d2            = 10;
        cfg_cb_d3            = 4;

        fa_cbm_update_full_t0(mock_cbm, 0);
        memset(cb_vt_cache, 0, sizeof(cb_vt_cache));

        int ok = (test_split_count == 44U && test_split_finish_count == 3U);
        for (uint32_t i = 0; ok && i < 44U; ++i) {
            if (test_split_order[i] != i) ok = 0;
        }

        cb_skip.always_items = saved_alw_ptr;
        cb_skip.woken_items  = saved_wok_ptr;
        cb_skip.n_always     = saved_n_alw;
        cb_skip.n_woken      = saved_n_wok;
        cb_skip.n_comb       = saved_n_comb;
        cb_skip.active_tick  = saved_act_tick;
        fa_cbm = saved_cbm;
        cb_detour_active = saved_cb_active;
        cb_skip_active = saved_skip_active;
        cfg_cb_batch = saved_batch;
        cfg_cb_d1 = saved_d1; cfg_cb_d2 = saved_d2; cfg_cb_d3 = saved_d3;
        OPT_CHECK(ok);
    }

    if (cb_skip.slab) {
        VirtualFree(cb_skip.slab, 0, MEM_RELEASE);
        cb_skip.slab = NULL;
        cb_skip.slab_cap = 0;
    }
    memset(&cb_skip, 0, sizeof(cb_skip));
    memset(&fa_cb_skip, 0, sizeof(fa_cb_skip));
    exe_base = saved_exe_base;
    return 0;
}

static void test_eol_link(FaEolNode *sent, uint8_t (*ents)[0x200], int n, uint32_t node_off, const int *perm) {
    FaEolNode *prev = sent;
    for (int i = 0; i < n; ++i) {
        FaEolNode *nd = (FaEolNode *)(ents[perm ? perm[i] : i] + node_off);
        prev->next = nd;
        nd->prev = prev;
        prev = nd;
    }
    prev->next = sent;
    sent->prev = prev;
}

static int test_eol_verify_order(const FaEolNode *sent, int n, int eol_idx, uint32_t node_off, int mode, uintptr_t pbase) {
    const FaEolNode *prev = sent;
    const FaEolNode *cur = sent->next;
    int seen = 0;
    uint64_t prev_key = 0;
    while (cur != sent) {
        if (!cur || cur->prev != prev || seen >= n) return 0;
        uint64_t key = eol_sort_key(cur, eol_idx, node_off, mode, pbase);
        if (seen > 0 && key < prev_key) return 0;
        prev_key = key;
        prev = cur;
        cur = cur->next;
        seen++;
    }
    return sent->prev == prev && seen == n;
}

static int test_eol_sort(void) {
    enum { N = 96 };
    static uint8_t ents[N][0x200];
    static uint8_t tgts[8][64];
    int perm[N];
    FaEolNode sent;
    uint8_t surface[0xe0] = {0}, map[0x1b8] = {0};
    *(void **)(surface + 0xd0) = map;
    int saved_mode = cfg_eol_sort;
    int saved_period = cfg_eol_sort_period;
    int saved_active = eol_sort_active;
    FaEolPosInfo saved_pos = fa_eol_pos;
    uint32_t seed = 0x12345678U;
    for (int i = 0; i < N; ++i) {
        memset(ents[i], 0, sizeof(ents[i]));
        seed = 1664525U * seed + 1013904223U;
        int32_t px = (int32_t)((seed % 200000U) - 100000U);
        seed = 1664525U * seed + 1013904223U;
        int32_t py = (int32_t)((seed % 200000U) - 100000U);
        uint64_t un = (uint64_t)(i + 1) * 3U + (seed & 1U);
        *(void **)(ents[i] + 0x70) = surface;
        memcpy(ents[i] + 0x50U, &px, 4);
        memcpy(ents[i] + 0x54U, &py, 4);
        memcpy(ents[i] + 0xa0U, &un, 8);
        *(void **)(ents[i] + 0x198U) = (i & 1) ? (void *)tgts[i & 7] : NULL;
        *(void **)(ents[i] + 0x1d0U) = (void *)tgts[(i + 3) & 7];
        perm[i] = N - 1 - i;
    }

    fa_eol_pos.pos_x_off     = 0x50U;
    fa_eol_pos.pos_y_off     = 0x54U;
    fa_eol_pos.unit_num_off  = 0xa0U;
    fa_eol_pos.valid         = 1U;
    fa_eol_pos.ins_tgt_valid = 1U;
    cfg_eol_sort_period      = 1;

    // Test modes 7, 8, 9 (address-independent), plus 1, 2, 3, 4, 5, 6
    static const int modes[] = { 7, 8, 9, 1, 2, 3, 4, 5, 6 };
    for (unsigned mi = 0; mi < sizeof(modes) / sizeof(modes[0]); ++mi) {
        int m = modes[mi];
        cfg_eol_sort = m;
        uint64_t s_before = sort_stat_sorts;
        test_eol_link(&sent, ents, N, 0xb8U, perm);
        eol_sort_maybe(&sent, EOL_IDX_INSERTER, 0xb8U);
        OPT_CHECK(sort_stat_sorts == s_before + 1U);
        OPT_CHECK(test_eol_verify_order(&sent, N, EOL_IDX_INSERTER, 0xb8U, m, (uintptr_t)pool_base));
    }

    // Mode 7 skips Projectile (node_off 0x88) & Radar (0xb8), sorts Asteroid using pos_tie
    cfg_eol_sort = 7;
    uint64_t s_before = sort_stat_sorts;
    test_eol_link(&sent, ents, N, 0x88U, perm);
    eol_sort_maybe(&sent, EOL_IDX_PROJECTILE, 0x88U);
    OPT_CHECK(sort_stat_sorts == s_before);
    test_eol_link(&sent, ents, N, 0xb8U, perm);
    eol_sort_maybe(&sent, EOL_IDX_RADAR, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before);
    eol_sort_maybe(&sent, EOL_IDX_ASTEROID, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before + 1U);
    OPT_CHECK(test_eol_verify_order(&sent, N, EOL_IDX_ASTEROID, 0xb8U, 7, (uintptr_t)pool_base));

    // Mode 1 skips non-Inserter
    cfg_eol_sort = 1;
    s_before = sort_stat_sorts;
    test_eol_link(&sent, ents, N, 0xb8U, perm);
    eol_sort_maybe(&sent, EOL_IDX_ASSEMBLER, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before);

    // Already sorted fast-skip, small-list skip, period skip, invalid-pos guard, corrupt prev abort
    cfg_eol_sort = 7;
    OPT_CHECK(eol_sort_list_impl(&sent, EOL_IDX_ASTEROID, 0xb8U, 7) == 1);
    uint64_t alr_before = sort_stat_already;
    OPT_CHECK(eol_sort_list_impl(&sent, EOL_IDX_ASTEROID, 0xb8U, 7) == 0);
    OPT_CHECK(sort_stat_already == alr_before + 1U);

    uint64_t sk_before = sort_stat_skips;
    test_eol_link(&sent, ents, 32, 0xb8U, NULL);
    OPT_CHECK(eol_sort_list_impl(&sent, EOL_IDX_INSERTER, 0xb8U, 7) == 0);
    OPT_CHECK(sort_stat_skips == sk_before + 1U);

    test_eol_link(&sent, ents, N, 0xb8U, perm);
    s_before = sort_stat_sorts;
    fa_eol_pos.valid = 0U;
    eol_sort_maybe(&sent, EOL_IDX_INSERTER, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before);
    fa_eol_pos.valid = 1U;

    uint64_t ab_before = sort_stat_aborts;
    sent.next->next->prev = &sent; // corrupt prev pointer
    OPT_CHECK(eol_sort_list_impl(&sent, EOL_IDX_INSERTER, 0xb8U, 7) == -1);
    OPT_CHECK(sort_stat_aborts == ab_before + 1U);

    // Replaying the same game tick must make the same scheduling decision.
    cfg_eol_sort_period = 64;
    cfg_eol_sort = 7;
    test_eol_link(&sent, ents, N, 0xb8U, perm);
    s_before = sort_stat_sorts;
    eol_sort_maybe(&sent, EOL_IDX_INSERTER, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before + 1U);
    test_eol_link(&sent, ents, N, 0xb8U, perm);
    map[0x1b0] = 1;
    eol_sort_maybe(&sent, EOL_IDX_INSERTER, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before + 1U); // skipped by period
    map[0x1b0] = 0;
    eol_sort_maybe(&sent, EOL_IDX_INSERTER, 0xb8U);
    OPT_CHECK(sort_stat_sorts == s_before + 2U);
    OPT_CHECK(test_eol_verify_order(&sent, N, EOL_IDX_INSERTER, 0xb8U, 7, (uintptr_t)pool_base));

    // Stats formatter sanity
    char sbuf[256];
    cfg_eol_sort = 6;
    fa_eol_sort_format_stats(sbuf, sizeof(sbuf));
    OPT_CHECK(strstr(sbuf, "[FA EOL SORT]") != NULL && strstr(sbuf, "inv=") != NULL);

    // Restore globals
    cfg_eol_sort = saved_mode;
    cfg_eol_sort_period = saved_period;
    eol_sort_active = saved_active;
    fa_eol_pos = saved_pos;
    return 0;
}

static int test_blend(void) {
    uint8_t b[0xa0] = {0}, prop[12] = {0};
    *(float *)(b + 8) = *(float *)(b + 0x48) = 0.5f;
    b[0x18] = b[0x58] = 32;
    OPT_CHECK(ac_rows(b, 8, prop) == 1);
    *(float *)b = 2.5f;
    *(float *)(b + 4) = 1.99f;
    OPT_CHECK(ac_rows(b, 8, prop) == 8);
    prop[8] = 1;
    OPT_CHECK(ac_rows(b, 8, prop) == 3);
    *(float *)(b + 4) = NAN;
    OPT_CHECK(ac_rows(b, 8, prop) == 8);
    return 0;
}

// Full reference recurrence, independent of the three-point specialization.
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#else
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#endif
static float test_weight(const float *k, int i, int degree, float t) {
    float a[3] = {0};
    if (t < k[i] || t >= k[i+degree+1]) return 0;
    for (int j = 0; j <= degree; ++j)
        a[j] = k[i+j] <= t && t < k[i+j+1];
    for (int d = 1; d <= degree; ++d) {
        float carry = fabs(a[0]) < 1e-6 ? 0 : a[0] * (t - k[i]) / (k[i+d] - k[i]);
        for (int j = 0; j <= degree-d; ++j) {
            double l = k[i+j+1], r = k[i+j+d+1];
            float q = a[j+1] == 0 ? 0 : (float)(a[j+1] / (r - l));
            a[j] = (float)(carry + (r - t) * q);
            carry = (float)((t - l) * q);
        }
    }
    return a[0];
}

static int test_sample(const AcnInput *in, int n, float t) {
    const float *k = (const float *)in->knots;
    const AcnPoint *p = (const AcnPoint *)in->points;
    AcnPoint pos = {0}, vel = {0};
    for (int i = 0; i < n; ++i) {
        float w = test_weight(k, i, 2, t);
        pos.x += p[i].x * w;
        pos.y += p[i].y * w;
    }
    for (int i = 1; i < n; ++i) {
        float w = test_weight(k, i, 1, t), factor = 2.f / (k[i+2] - k[i]);
        vel.x += (p[i].x - p[i-1].x) * factor * w;
        vel.y += (p[i].y - p[i-1].y) * factor * w;
    }
    AcnPoint out[2];
    OPT_CHECK(ac_interpolate(in, t, out));
    OPT_CHECK(!memcmp(out, &pos, sizeof(pos)) && !memcmp(out + 1, &vel, sizeof(vel)));
    return 0;
}
#if defined(__clang__)
#pragma clang fp contract(on)
#elif defined(_MSC_VER)
#pragma float_control(pop)
#else
#pragma GCC pop_options
#endif

static int test_spline(void) {
    AcnPoint p[64], out[2];
    float knots[67] = {0};
    AcnInput in = {2, 0, (uintptr_t)p, 0, (uintptr_t)(p + 64), (uintptr_t)knots, 0};
    uint32_t seed = 7;
    for (int n = 3; n <= 64; ++n) {
        in.points_end = (uintptr_t)(p + n);
        in.knots_end = (uintptr_t)(knots + n + 3);
        for (int i = 0; i < n; ++i) {
            seed = 1664525u * seed + 1013904223u;
            p[i].x = (int32_t)seed / 103.0;
            p[i].y = (int32_t)(seed ^ 0x12345678) / 13.0;
            if (i >= 3) knots[i] = (i - 2 + (seed & 255) / 512.f) / (n - 2);
        }
        knots[n] = knots[n+1] = knots[n+2] = 1;
        for (int i = 1; i < 128; ++i) OPT_CHECK(!test_sample(&in, n, i / 128.f));
        for (int i = 3; i < n; ++i) OPT_CHECK(!test_sample(&in, n, knots[i]));
    }
    OPT_CHECK(!ac_interpolate(&in, 0, out) && !ac_interpolate(&in, 1, out));
    knots[3] = 0;
    OPT_CHECK(!ac_interpolate(&in, .5f, out));
    return 0;
}

static int test_chart_batch(void) {
    // Wrapped deque, front/back priority, duplicate and growth fallback.
    static uint8_t chart[160], surface[224], map[448], node[64], nil[32];
    static uint8_t chunks[24][0x14b0];
    static uint64_t ticks[24], bits[64], data[24];
    static uint8_t *subs[24], *cells[24];
    static FaChartCol cols[2];
    memset(bits, 0, sizeof(bits));
    *(void **)(chart + 0x58) = bits;
    *(void **)(chart + 0x60) = bits + 64;
    *(void **)(chart + 0x70) = nil;
    *(void **)(nil + 8) = node;
    *(void **)node = *(void **)(node + 16) = nil;
    *(uint64_t *)(node + 32) = 80;
    ChartDeque *q = (ChartDeque *)(node + 40);
    q->head = 23;
    q->size = 0;
    q->cap = 24;
    q->data = data;
    for (unsigned i = 0; i < 24; ++i) {
        ticks[i] = 80;
        subs[i] = (uint8_t *)&ticks[i];
        cells[i] = chunks[i];
        *(uint64_t *)(chunks[i] + 0x14a8) = 79;
    }
    cols[0].entries = (const uint64_t *const *)subs;
    cols[1].entries = (const uint64_t *const *)cells;
    cols[0].y_hi = cols[1].y_hi = 24;
    *(void **)(chart + 24) = cols;
    *(void **)(surface + 24) = cols + 1;
    chart[36] = surface[36] = 1;
    *(void **)(surface + 0xd0) = map;
    *(uint64_t *)(map + 0x1b0) = 120;
    uint8_t *last = NULL;
    for (uint64_t i = 0; i < 24; ++i) {
        uint64_t pos = i << 32;
        OPT_CHECK(chart_submit_one(chart, (const uint8_t *)&pos, &last) == CHART_APPEND);
    }
    {
        uint64_t pos0 = 0;
        OPT_CHECK(chart_submit_one(chart, (const uint8_t *)&pos0, &last) == CHART_DUPLICATE);
        OPT_CHECK(q->size == 24 && q->head == 23 && data[23] == 0 && data[0] == (UINT64_C(1) << 32));
        uint64_t pos_oob = UINT64_C(1) << 40;
        OPT_CHECK(chart_submit_one(chart, (const uint8_t *)&pos_oob, &last) == CHART_NATIVE);
    }
    *(uint64_t *)(chunks[18] + 0x14a8) = 80;
    chart_drain(chart, surface, node, 1);
    OPT_CHECK(q->size == 24);
    chart_drain(chart, surface, node, 0);
    OPT_CHECK(q->size == 6 && q->head == 17 && ticks[17] == 120 && ticks[18] == 80);
    {
        uint64_t pos0 = 0;
        OPT_CHECK(chart_submit_one(chart, (const uint8_t *)&pos0, &last) == CHART_NATIVE);
    }
    *(uint64_t *)(chunks[18] + 0x14a8) = 79;
    chart_drain(chart, surface, node, 0);
    OPT_CHECK(q->size == 1 && q->head == 22 && ticks[22] == 120 && ticks[23] == 80);
    return 0;
}

static uint8_t *test_flow_find(uint8_t *map, const uint8_t *key) {
    uint8_t **range = (uint8_t **)map;
    for (uint8_t *p = range[0]; p < range[1]; p += 16)
        if (!memcmp(p, key, 3)) return p + 8;
    return NULL;
}

static int test_craft_flow(void) {
    uint8_t pairs[32] = { 7, 0, 1 }, key[4] = { 7, 0, 2, 0xff };
    uint8_t *range[2] = { pairs, pairs + sizeof(pairs) };
    memcpy(pairs + 16, key, 3);
    CraftFlowLookup saved = cflow_native;
    cflow_native = test_flow_find;
    OPT_CHECK(cflow_live((uint8_t *)range, key) == pairs + 24);
    OPT_CHECK(cflow_shadow((uint8_t *)range, key) == pairs + 24);
    range[0] += 16;
    OPT_CHECK(cflow_live((uint8_t *)range, key) == pairs + 24);
    OPT_CHECK(cflow_stats.checks && !cflow_stats.mism);
    cflow_native = saved;
    return 0;
}

static unsigned test_orbit_calls;
static uint32_t test_orbit_native(const uint8_t *point, const uintptr_t *items) {
    (void)point;
    test_orbit_calls++;
    return *(uint32_t *)items[0];
}

static uint32_t test_orbit_clobber(const uint8_t *point, const uintptr_t *items) {
    volatile double x = *(const double *)items;
    (void)point;
    x = x + 1;
    return (uint32_t)x;
}

static int test_orbit_slots(void) {
    uint8_t point[0x1d0] = {0};
    uint64_t data[8] = { 7 };
    uintptr_t items[] = { (uintptr_t)data, (uintptr_t)(data + 8) };
    OrbitCount saved = orbit_native;
    int mode = cfg_orbit_slots;
    orbit_native = test_orbit_native;
    cfg_orbit_slots = 1;
    test_orbit_calls = 0;
    orbit_enter();
    OPT_CHECK(orbit_count(point, items) == 7 && orbit_count(point, items) == 7);
    OPT_CHECK(test_orbit_calls == 1);
    data[0]++;
    OPT_CHECK(orbit_count(point, items) == 8);
    orbit_enter(); // a script error in an event left the last update without the end
    OPT_CHECK(orbit_count(point, items) == 8 && orbit_count(point, items) == 8 && test_orbit_calls == 3);
    orbit_leave();
    OPT_CHECK(orbit_count(point, items) == 8 && orbit_count(point, items) == 8 && test_orbit_calls == 5);
    orbit_enter();
    OPT_CHECK(orbit_count(point, items) == 8 && test_orbit_calls == 6);
    orbit_leave();
    cfg_orbit_slots = mode;
    orbit_native = saved;

    // The entry keeps xmm0: mov rax, 1.5; movq xmm0, rax; mov rax, entry; jmp rax
    uint8_t *page = fa_alloc_exec_page(0, 4096);
    OPT_CHECK(page);
    double value = 1.5, slots = 7;
    uintptr_t entry = (uintptr_t)page + 64;
    memcpy(page, "\x48\xb8", 2);
    memcpy(page + 2, &value, 8);
    memcpy(page + 10, "\x66\x48\x0f\x6e\xc0\x48\xb8", 7);
    memcpy(page + 17, &entry, 8);
    memcpy(page + 25, "\xff\xe0", 2);
    OPT_CHECK(orbit_entry_code((uintptr_t)test_orbit_clobber, page + 64) <= 40 && fa_seal_code(page, 4096));
    memcpy(items, &slots, 8);
    OPT_CHECK(((double (*)(const uint8_t *, const uintptr_t *))(uintptr_t)page)(point, items) == 1.5);
    OPT_CHECK(((OrbitCount)entry)(point, items) == 8);
    VirtualFree(page, 0, MEM_RELEASE);
    return 0;
}

static int test_craft_items(void) {
    uint8_t rec[0x398] = {0}, inv[32] = {0}, stack[24] = {0}, in[0x48] = {0};
    uint8_t machine[0x188] = {0}, out[0x78] = {0}, quality[2] = {0};
    *(void **)(rec + 0x1e8) = in;
    *(void **)(rec + 0x1f0) = in + sizeof(in);
    *(void **)(inv + 8) = stack;
    inv[16] = rec[0x390] = 1;
    in[8] = stack[4] = 9;
    in[0x18] = 4;
    OPT_CHECK(ci_take(inv, NULL, rec, 0) == CI_MISSING);
    stack[0] = 4;
    OPT_CHECK(ci_take(inv, NULL, rec, 0) == CI_OK);
    OPT_CHECK(ci_take(inv, NULL, rec, 1) == CI_MISSING);
    in[0x40] = 1;
    OPT_CHECK(ci_take(inv, NULL, rec, 1) == CI_NATIVE);
    *(void **)(rec + 0x230) = out;
    *(void **)(rec + 0x238) = out + sizeof(out);
    *(void **)(machine + 0x178) = stack;
    machine[0x180] = rec[0x388] = 1;
    out[0x50] = 1;
    OPT_CHECK(ci_give(machine, rec, quality) == CI_NATIVE);
    stack[4] = 0;
    OPT_CHECK(ci_give(machine, rec, quality) == CI_OK);
    return 0;
}

static int test_hub_counts(void) {
    uint8_t hub[0x250] = {0}, point[0x1d0] = {0}, proto[0x330] = {0};
    uintptr_t vt[128] = {0};
    vt[HBC_GET_INVENTORY / 8] = hbc_get_inventory;
    *(void **)hub = vt;
    *(void **)(hub + HBC_PROTOTYPE) = proto;
    *(void **)(hub + HBC_REQUESTER) = point;
    *(void **)(point + HBC_OWNER) = hub;
    point[HBC_MODE] = HBC_MODE_REQUESTER;
    uint8_t *inventory = hub + HBC_MAIN;
    *(void **)(point + HBC_READS) = &inventory;
    *(void **)(point + HBC_READS + 8) = &inventory + 1;
    FaHbcPair pairs[] = { { 1, 0, 0, 3 }, { 1, 1, 0, 5 } }, dst[2];
    FaHbcMap totals = {pairs, pairs + 2, pairs + 2}, map = {dst, dst, dst + 2};
    memcpy(point + HBC_COUNTS, &totals, sizeof(totals));
    OPT_CHECK(!hbc_totals(hub));
    proto[HBC_FIXED] = 0x20;
    OPT_CHECK(hbc_totals(hub));
    hbc_fill(hub, hbc_totals(hub), &map, 0);
    OPT_CHECK(map.last == dst + 2 && !memcmp(dst, pairs, sizeof(dst)));
    point[HBC_CURSOR] = 1;
    OPT_CHECK(!hbc_totals(hub));
    return 0;
}

static int test_craft_step(void) {
    uint8_t m[0x300] = {0}, rec[0x300] = {0}, proto[0x1460] = {0}, es[48] = {0};
    uint8_t chunk[0x1450] = {0}, surface[0x820] = {0};
    double quality = 1;
    *(void **)(m + 0x48) = proto;
    *(void **)(m + 0x1f0) = es;
    *(void **)(m + 0xc8) = chunk;
    *(void **)(chunk + 0x1448) = surface;
    *(void **)(proto + 0x1418) = &quality;
    *(double *)(proto + 0x718) = 2;
    *(double *)(proto + 0x720) = 60;
    *(double *)(es + 0x20) = 4;
    es[0x10] = 1;
    *(double *)(m + 0x248) = 1;
    *(double *)(rec + 0x278) = 3;
    CraftStep step;
    OPT_CHECK(cstep_predict(m, rec, &step) && step.progress == 2 && step.left == 2);
    *(double *)(rec + 0x278) = 2;
    OPT_CHECK(!cstep_predict(m, rec, &step));
    *(double *)(rec + 0x278) = 3;
    *(double *)(es + 0x20) = 1;
    OPT_CHECK(!cstep_predict(m, rec, &step));

    // Every product is rounded before the next operation, as in the game
    uint32_t seed = 11;
    *(int32_t *)(rec + 0x288) = 30000;
    *(double *)(rec + 0x278) = 50;
    for (int i = 0; i < 2000; i++) {
        volatile double v[8];
        int32_t effects[3];
        for (int j = 0; j < 3; j++) {
            seed = 1664525u * seed + 1013904223u;
            effects[j] = (int32_t)((seed >> 8) % 30000U) - 7000;
        }
        memcpy(m + 0x218, effects, 12);
        quality = 1 + (seed & 7) * 0.3;
        v[0] = *(double *)(proto + 0x718) = 1000.0 + (seed >> 12) / 7.0;
        v[1] = *(double *)(proto + 0x720) = 1.0 + (seed & 31) / 9.0;
        v[2] = *(double *)(es + 0x20) = v[0] * 5 + (seed >> 3) / 11.0;
        v[3] = *(double *)(m + 0x248) = 0.1 + i / 101.0;
        v[4] = *(double *)(m + 0x1f8) = i / 77.0;
        v[5] = effects[0] / 10000.0;
        v[5] = v[5] + 1.0;
        v[0] = v[0] * v[5];                          // energy
        v[1] = v[1] * quality;
        v[5] = effects[1] / 10000.0;
        v[5] = v[5] + 1.0;
        v[1] = v[1] * v[5];                          // speed
        v[6] = v[1] / 60.0;                          // progress
        v[7] = effects[2] < 0 ? 0 : effects[2] / 10000.0;
        v[7] = v[6] * v[7];                          // productivity
        v[0] = v[2] - v[0];
        v[3] = v[3] + v[6];
        v[4] = v[4] + v[7];
        OPT_CHECK(cstep_predict(m, rec, &step));
        OPT_CHECK(step.left == v[0] && step.speed == v[1] && step.progress == v[3] && step.bonus == v[4]);
    }
    return 0;
}

static int test_ins_stacks(void) {
    uint8_t ins[0x168] = {0}, slots[24 * 10] = {0};
    const uint8_t *last = NULL;
    int saved = cfg_ins_stacks;
    cfg_ins_stacks = 1;
    slots[4] = 3;
    OPT_CHECK(isk_search(slots + sizeof(slots), slots, &last, ins) == slots + 24);
    ins[ISK_HAND] = 3;
    for (unsigned i = 1; i < 10; ++i) slots[24 * i + 4] = 1;
    OPT_CHECK(isk_search(slots + sizeof(slots), slots, &last, ins) == slots + 24);
    slots[24 * 3 + 8] = 1;
    OPT_CHECK(isk_search(slots + sizeof(slots), slots, &last, ins) == slots + 96);

    // Compare mode: the native loop looks at every stack. One pass stops twice where
    // the search does, the other leaves the loop on the way. Each inventory is searched once, not again for each stack
    uint64_t checks = isk_stats.checks, mism = isk_stats.mism, scans = isk_stats.scans;
    cfg_ins_stacks = 2;
    for (int early = 0; early < 2; early++) {
        last = NULL;
        for (const uint8_t *end = slots + sizeof(slots); end > slots + (early ? 120 : 0); end -= 24) {
            OPT_CHECK(isk_search(end, slots, &last, ins) == end);
            if (isk_key(end - 24) && (!last || isk_key(last) != isk_key(end - 24))) last = end - 24;
        }
        OPT_CHECK(isk_stats.checks - checks == 2 && isk_stats.mism == mism);
    }
    last = NULL;
    isk_search(slots + sizeof(slots), slots, &last, ins);
    OPT_CHECK(isk_stats.checks - checks == 3 && isk_stats.mism - mism == 1 && isk_stats.scans - scans <= 8);
    isk_expect.next = isk_expect.begin;
    isk_stats.mism = mism;
    cfg_ins_stacks = saved;
    return 0;
}

// FA_RADAR_OPT=2 calls a copy of the native function, which has a branch at its start
// and a table next to it
static int test_radar_copy(void) {
    static const uint8_t code[] = {
        0x85,0xc9, 0x78,0x0b,              // test ecx, ecx; js negative
        0x48,0x8d,0x05,0x35,0,0,0,         // lea rax, [rip + table], 64 bytes from the start
        0x48,0x8b,0x00, 0xc3, 0x31,0xc0, 0xc3 // mov rax, [rax]; ret; negative: xor eax, eax; ret
    };
    uint8_t *page = fa_alloc_exec_page(0, 4096);
    OPT_CHECK(page);
    memcpy(page, code, sizeof(code));
    page[64] = 42;
    OPT_CHECK(fa_seal_code(page, 4096));
    radar_morton_fn copy = (radar_morton_fn)(uintptr_t)radar_copy_native((uintptr_t)page, sizeof(code));
    OPT_CHECK(copy && (uintptr_t)copy != (uintptr_t)page && copy(1, 0) == 42 && copy(-1, 0) == 0);
    OPT_CHECK(!radar_copy_native((uintptr_t)page, 15)); // a branch leaves the function
    VirtualFree((void *)(uintptr_t)copy, 0, MEM_RELEASE);
    VirtualFree(page, 0, MEM_RELEASE);
    return 0;
}

static int test_eol_pred(void) {
    FaEolPredSlot slot = {0};
    FaEolPred p;
    OPT_CHECK(!eol_pred_begin(&p, &slot));
    slot.wanted = 64;
    OPT_CHECK(eol_pred_begin(&p, &slot));
    for (unsigned i = 0; i < 64; i++) p.b[i] = i + 1;
    eol_pred_end(&p, &slot, 64);
    OPT_CHECK(eol_pred_begin(&p, &slot));
    OPT_CHECK(eol_pred_resync(&p, 4, 5) && p.c == 4);
    OPT_CHECK(!eol_pred_resync(&p, 14, 33));
    OPT_CHECK(eol_pred_resync(&p, 14, 15) && p.c == 14);
    eol_pred_end(&p, &slot, 0);
    OPT_CHECK(slot.prev[0] == 0);
    eol_pred_unmap(slot.prev, slot.cap);
    eol_pred_unmap(slot.next, slot.cap);
    return 0;
}

FA_EXPORT int __cdecl fa_test_opts(void) {
    int err = test_patches();
    if (!err) err = test_ins_stacks();
    if (!err) err = test_craft_step();
    if (!err) err = test_hub_counts();
    if (!err) err = test_craft_items();
    if (!err) err = test_orbit_slots();
    if (!err) err = test_craft_flow();
    if (!err) err = test_priority_table();
    if (!err) err = test_entities();
    if (!err) err = test_eol_unwind();
    if (!err) err = test_eol_sort();
    if (!err) err = test_eol_pred();
    if (!err) err = test_radar_copy();
    if (!err) err = test_cb_skip();
    if (!err) err = test_blend();
    if (!err) err = test_spline();
    if (!err && fa_has_bmi2()) err = test_radar();
    if (!err && fa_has_bmi2()) err = test_chart_batch();
    if (err || !fa_has_avx2()) return err;
    err = test_energy();
    if (!err) err = test_workers();
    en_sp_thread_detach();
    return err;
}
