// Preserve the group's updateOrder for MultithreadingOutput::finish.
// Promoted suffix groups and the rest each use a monotonic output bank.
static int cfg_tl_schedule, tl_schedule_active;
static uint32_t tl_window, tl_threshold;
static uint64_t tl_plans, tl_promoted, tl_passes;
typedef struct {
    unsigned mgr_common_ctx_off, grp_ctx_off, grp_mgr_off, grp_all_cnt_off,
             grp_order_off, grp_act_cnt_off, grp_act_sent_off, grp_cursor_off;
} FaTlScheduleInfo;

#define FA_TL_MAX_W 64U
#define FA_TL_MAX_WIN 256U
enum {
    FA_TL_PLAN_OK           = 0,
    FA_TL_PLAN_BAD_W        = 1,
    FA_TL_PLAN_TOO_SMALL    = 2,
    FA_TL_PLAN_NO_HEAVY     = 3,
    FA_TL_PLAN_TOO_MANY     = 4,
    FA_TL_PLAN_INVALID_GRP  = 5
};

typedef struct {
    uint32_t  H;
    uint32_t  P;
    uint32_t  S;
    uint32_t  W;
    uint32_t  promoted[FA_TL_MAX_WIN];
    uint32_t  rest[FA_TL_MAX_WIN];
} FaTlLivePlan;

static int fa_tl_build_plan_pure(
    uintptr_t mgr,
    const uint8_t *const *active_groups,
    uint64_t N,
    uint32_t W,
    uint32_t win_cap,
    uint32_t thresh,
    const FaTlScheduleInfo *info,
    FaTlLivePlan *out_plan,
    uint32_t *out_reason)
{
    if (out_reason) *out_reason = FA_TL_PLAN_BAD_W;
    if (!out_plan) return 0;
    out_plan->H = 0U;
    out_plan->P = 0U;
    out_plan->S = 0U;
    out_plan->W = W;
    if (W < 2U || W > FA_TL_MAX_W) return 0;
    if (!active_groups || !info) {
        if (out_reason) *out_reason = FA_TL_PLAN_INVALID_GRP;
        return 0;
    }
    if (N < 4ULL * (uint64_t)W || N >= 0xffffffffULL) {
        if (out_reason) *out_reason = FA_TL_PLAN_TOO_SMALL;
        return 0;
    }
    if (win_cap == 0U || win_cap > FA_TL_MAX_WIN) win_cap = FA_TL_MAX_WIN;
    uint64_t half = N >> 1;
    uint32_t S = (half < (uint64_t)win_cap) ? (uint32_t)half : win_cap;
    uint32_t P = (uint32_t)(N - (uint64_t)S);
    uintptr_t expected_ctx = mgr + info->mgr_common_ctx_off;
    uint32_t H = 0U, R = 0U;

    for (uint32_t i = P; i < (uint32_t)N; i++) {
        const uint8_t *g = active_groups[i];
        if (!g || ((uintptr_t)g & 7U) != 0U) {
            if (out_reason) *out_reason = FA_TL_PLAN_INVALID_GRP;
            return 0;
        }
        uintptr_t g_mgr = 0, g_ctx = 0, g_cur = 0, s_next = 0, s_prev = 0;
        uint64_t g_all = 0, g_act = 0;
        uint32_t g_ord = 0;
        memcpy(&g_ctx,  g + info->grp_ctx_off,      8);
        memcpy(&g_mgr,  g + info->grp_mgr_off,      8);
        memcpy(&g_all,  g + info->grp_all_cnt_off,  8);
        memcpy(&g_ord,  g + info->grp_order_off,    4);
        memcpy(&g_act,  g + info->grp_act_cnt_off,  8);
        memcpy(&s_next, g + info->grp_act_sent_off, 8);
        memcpy(&s_prev, g + info->grp_act_sent_off + 8U, 8);
        memcpy(&g_cur,  g + info->grp_cursor_off,   8);
        uintptr_t sent_addr = (uintptr_t)(g + info->grp_act_sent_off);
        if (g_mgr != mgr || g_ctx != expected_ctx || g_ord != i || g_cur != 0U ||
            g_act == 0ULL || g_act > g_all ||
            s_next == sent_addr || s_prev == sent_addr || s_next == 0U || s_prev == 0U) {
            if (out_reason) *out_reason = FA_TL_PLAN_INVALID_GRP;
            return 0;
        }
        if (g_act >= (uint64_t)thresh) {
            if (H >= W) {
                if (out_reason) *out_reason = FA_TL_PLAN_TOO_MANY;
                return 0;
            }
            out_plan->promoted[H++] = i;
        } else {
            out_plan->rest[R++] = i;
        }
    }

    if (H == 0U) {
        if (out_reason) *out_reason = FA_TL_PLAN_NO_HEAVY;
        return 0;
    }
    out_plan->H = H;
    out_plan->P = P;
    out_plan->S = S;
    out_plan->W = W;
    if (out_reason) *out_reason = FA_TL_PLAN_OK;
    return 1;
}

static inline void fa_tl_select_pure(const FaTlLivePlan *p, uint64_t q, uint32_t w,
                                     uint32_t *out_idx, uint32_t *out_bank) {
    if (!p || p->H == 0U) {
        if (out_idx)  *out_idx  = (uint32_t)q;
        if (out_bank) *out_bank = w;
        return;
    }
    if (q < (uint64_t)p->H) {
        if (out_idx)  *out_idx  = p->promoted[q];
        if (out_bank) *out_bank = w;
        return;
    }
    uint64_t j = q - (uint64_t)p->H;
    if (j < (uint64_t)p->P) {
        if (out_idx)  *out_idx  = (uint32_t)j;
        if (out_bank) *out_bank = p->W + w;
        return;
    }
    if (out_idx)  *out_idx  = p->rest[j - (uint64_t)p->P];
    if (out_bank) *out_bank = p->W + w;
}


static FA_ALIGNED(64) FaTlLivePlan tl_plan;
static void *volatile tl_owner;
static void (*tl_prepare_native)(uint8_t *, uint64_t, uint32_t);
static void (*tl_update_native)(uint8_t *, uint32_t);
static void (*tl_finish_native)(uint8_t *);
static void (*tl_line_update)(uint8_t *, uint64_t, unsigned);
static void (*tl_output_finish)(uint8_t *, uint32_t);
static uintptr_t tl_context_vtable;

static void tl_prepare(uint8_t *mgr, uint64_t tick, uint32_t workers) {
    if (workers < 2 || workers > FA_TL_MAX_W ||
        InterlockedCompareExchangePointer(&tl_owner, mgr, NULL)) {
        tl_prepare_native(mgr, tick, workers);
        return;
    }
    tl_plan.H = 0;
    tl_prepare_native(mgr, tick, cfg_tl_schedule == 1 ? 2 * workers : workers);
    const uint8_t *const *groups = *(const uint8_t *const **)(mgr + 0x28);
    uint64_t count = (fa_read_u64(mgr + 0x30) - (uintptr_t)groups) / 8;
    static const FaTlScheduleInfo layout = {0x40, 0x10, 0x18, 0x20, 0x38, 0x40, 0x48, 0x58};
    tl_passes++;
    if (fa_tl_build_plan_pure((uintptr_t)mgr, groups, count, workers,
                              tl_window, tl_threshold, &layout, &tl_plan, NULL)) {
        tl_plans++;
        tl_promoted += tl_plan.H;
        if (cfg_tl_schedule != 1) tl_plan.H = 0;
    }
}

static void tl_update(uint8_t *mgr, uint32_t worker) {
    if (InterlockedCompareExchangePointer(&tl_owner, NULL, NULL) != mgr ||
        !tl_plan.H || worker >= tl_plan.W) {
        tl_update_native(mgr, worker);
        return;
    }
    uint8_t **groups = *(uint8_t ***)(mgr + 0x28);
    uint64_t n = (fa_read_u64(mgr + 0x30) - (uintptr_t)groups) / 8;
    uint64_t tick = fa_read_u64(*(const uint8_t **)(mgr + 8) + 0x1b0);
    uint8_t *outputs = *(uint8_t **)(mgr + 0x68);
    for (;;) {
        uint64_t q = fa_atomic_fetch_add_u64((volatile uint64_t *)(mgr + 0x80), 1);
        if (q >= n) break;
        uint32_t index, bank;
        fa_tl_select_pure(&tl_plan, q, worker, &index, &bank);
        uint8_t *group = groups[index];
        uint8_t *output = outputs + 56U * bank;
        // TransportLineManager::update's scoped context and mutable iterator.
        uintptr_t *ctx = (uintptr_t *)(group + 0x10);
        uintptr_t scoped[] = { tl_context_vtable, (uintptr_t)output, (uintptr_t)ctx, *ctx };
        *ctx = (uintptr_t)scoped;
        uint8_t *sent = group + 0x48;
        uint8_t **cursor = (uint8_t **)(group + 0x58);
        *cursor = *(uint8_t **)sent;
        while (*cursor != sent) {
            uint8_t *line = *cursor - 0x20;
            *cursor = *(uint8_t **)*cursor;
            if (*cursor != sent) {
                for (int i = 0; i < 5; ++i) fa_prefetch_t0(*cursor - 0x20 + 64 * i);
            }
            tl_line_update(line, tick, 0);
        }
        *cursor = NULL;
        *ctx = scoped[3];
        tl_output_finish(output, fa_read_u32(group + 0x38));
    }
}

static void tl_finish(uint8_t *mgr) {
    tl_finish_native(mgr);
    InterlockedCompareExchangePointer(&tl_owner, NULL, mgr);
}

static int tl_install(void) {
    int steam = fa_2128 == FA_2128_STEAM;
    uintptr_t prep = exe_base + (steam ? 0x20d050 : 0x213070);
    uintptr_t update = prep + 0xc0, finish = prep + 0x5f0;
    tl_context_vtable = update + 0x61 + (int32_t)fa_read_u32((const uint8_t *)update + 0x5d);
    tl_line_update = (void (*)(uint8_t *, uint64_t, unsigned))(exe_base + (steam ? 0x2047d0 : 0x20a7f0));
    tl_output_finish = (void (*)(uint8_t *, uint32_t))(exe_base + (steam ? 0x1129e40 : 0x112c090));
    tl_prepare_native = (void (*)(uint8_t *, uint64_t, uint32_t))fa_build_trampoline(prep, 0xb6);
    tl_update_native = (void (*)(uint8_t *, uint32_t))fa_build_trampoline(update, 0x190);
    tl_finish_native = (void (*)(uint8_t *))fa_build_trampoline(finish, 0x9a);
    FaPatch patches[] = {
        fa_jump_patch(prep, (uintptr_t)tl_prepare),
        fa_jump_patch(update, (uintptr_t)tl_update),
        fa_jump_patch(finish, (uintptr_t)tl_finish)
    };
    if (tl_prepare_native && tl_update_native && tl_finish_native &&
        fa_apply_patches(patches, 3)) return 1;
    if (tl_prepare_native) VirtualFree((void *)(uintptr_t)tl_prepare_native, 0, MEM_RELEASE);
    if (tl_update_native) VirtualFree((void *)(uintptr_t)tl_update_native, 0, MEM_RELEASE);
    if (tl_finish_native) VirtualFree((void *)(uintptr_t)tl_finish_native, 0, MEM_RELEASE);
    return 0;
}
