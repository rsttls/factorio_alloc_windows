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
                src[i].capacity = 8;
            }
            OPT_CHECK(gd[k](&g) == 49.0);
            ud[k](&g, 0.1, &stats);
            for (int i = 0; i < 7; i++) OPT_CHECK(src[i].buf == 1.7000000000000002);
            OPT_CHECK(g.total == -1 && stats == 4.9f && !ctx->pending_live);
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

FA_EXPORT int __cdecl fa_test_opts(void) {
    if (fa_has_avx2()) return test_energy();
    return 0;
}
