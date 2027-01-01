#ifndef FA_TYPES_H
#define FA_TYPES_H

// ============================================================================
// Port of factorio_alloc.c (Linux LD_PRELOAD) to Windows x64 (MSVC / Clang-CL /
// MinGW-w64), all features but FA_HUGE_TEXT:
// - Unified 128 GiB contiguous virtual window:
//     * Uses Win10 1903+ / Win11 VirtualAlloc2 placeholders +
//       MEM_EXTENDED_PARAMETER_NONPAGED_HUGE to lazily back the pool on demand
//       in 1 GiB Huge Page slices (FA_LAZY=1), stepping down to 2 MiB Large
//       Pages (1 GiB / 256 MiB) + seamless lazy 4 KiB demand-committed overflow
//     * Automatic fallback to single VirtualAlloc(MEM_LARGE_PAGES) or pure
//       demand-committed 4 KiB pages if SeLockMemoryPrivilege is unavailable
//     * 2 MiB large-page-backed metadata (page_metas, pc_table, 16 MiB meta_lp_pool)
// - 64 KiB base page quantum + compact 32-byte PageMeta:
//     * 64 KiB -> 2 MiB geometric slabs for small/medium classes (<= 32832 B)
//     * Power-of-two aligned arenas (128 B .. 32 KiB) for aligned allocations
//     * K x 64 KiB colored multi-page spans for large arrays (> 32832 B)
//     * VirtualAlloc OS fallback if pool is exceeded or alignment > 64 KiB
// - Fast Windows x64 call-site unwrapper using .pdata UNWIND_INFO
//   (RtlLookupFunctionEntry) + epilogue inspection + TEB stack-bounds check,
//   cached in a 16,384-entry single-word atomic wrap_cache:
//     * Unwraps MSVC static CRT HeapAlloc <- _malloc_base <- malloc <- operator new
//       in ~3 ns steady-state with zero hardcoded binary offsets or PDBs
// - Call-site promotion (up to 16384 arenas), sites of one function share an
//   arena (FA_SYM=1, bounds from .pdata) + 2 KiB TLS lookaside cache
// - Exact binary min-heap per arena + lowest-bit bitmap compaction +
//   next-fit within the current slab (FA_NEXT_FIT) +
//   single-slab recycle hysteresis (FA_RECYCLE_HYST=1)
// - Idle 2 MiB chunks of 4 KiB pages go back to Windows (FA_TRIM=1)
// - Optional prefetching for the control behaviors of Factorio 2.x (FA_CB_OPT)
// - Lock-free 64 x 16 per-arena TLS magazine for worker threads only
//   (flushed automatically in DllMain DLL_THREAD_DETACH)
// - 64B cache-line alignment (>= 240 B) + odd-64B anti-aliasing (>= 512 B) +
//   4 KiB L1d coloring on even-64B / small slabs
// - Automatic PE IAT hooking of factorio.exe for BOTH static /MT CRT
//   (HeapAlloc/HeapReAlloc/HeapFree/HeapSize) and dynamic /MD CRT (ucrtbase)
// - Optional built-in version.dll drop-in proxy (-DFA_PROXY_VERSION) so you
//   can drop version.dll straight into Factorio\bin\x64\ with no injector!
// ============================================================================

// Dynamic Win8+ ntdll!RtlWaitOnAddress / RtlWakeAddressSingle (zero extra link deps)
typedef LONG (WINAPI *PFN_RtlWaitOnAddress)(volatile VOID *, PVOID, SIZE_T, PLARGE_INTEGER);
typedef VOID (WINAPI *PFN_RtlWakeAddressSingle)(PVOID);
typedef BOOLEAN (WINAPI *PFN_RtlDllShutdownInProgress)(VOID);
static PFN_RtlWaitOnAddress         pRtlWaitOnAddress;
static PFN_RtlWakeAddressSingle     pRtlWakeAddressSingle;
static PFN_RtlDllShutdownInProgress pRtlDllShutdownInProgress;

// Returns 0 when nobody will release the lock. ExitProcess ends all other threads first
// and then runs the exit code of every DLL, which can still allocate and free.
// Locking again after a success needs no check, no other thread runs at that point.
FA_INLINE int fa_lock(volatile int32_t *lk) {
    if (FA_LIKELY(fa_atomic_cas_i32(lk, 0, 1))) {
        return 1;
    }
    if (pRtlDllShutdownInProgress && pRtlDllShutdownInProgress()) return 0;
    for (int i = 0; i < 256; i++) {
        if (fa_atomic_load_i32_relaxed(lk) == 0 && fa_atomic_cas_i32(lk, 0, 1)) {
            return 1;
        }
        FA_PAUSE();
    }
    DWORD saved_err = GetLastError();
    if (pRtlWaitOnAddress && pRtlWakeAddressSingle) {
        int32_t two = 2;
        while (fa_atomic_xchg_i32(lk, 2) != 0) {
            pRtlWaitOnAddress(lk, &two, sizeof(int32_t), NULL);
        }
    } else {
        while (fa_atomic_xchg_i32(lk, 1) != 0) {
            SwitchToThread();
        }
    }
    SetLastError(saved_err);
    return 1;
}

FA_INLINE void fa_unlock(volatile int32_t *lk) {
    if (FA_UNLIKELY(fa_atomic_xchg_i32(lk, 0) == 2)) {
        if (pRtlWakeAddressSingle) {
            DWORD saved_err = GetLastError();
            pRtlWakeAddressSingle((PVOID)(uintptr_t)lk);
            SetLastError(saved_err);
        }
    }
}

// ============================================================================
// Core Constants & Data Structures (Identical Geometry to Linux Version)
// ============================================================================
#define PAGE_SHIFT        16ULL                        // 64 KiB base quantum
#define PAGE_SIZE_FA      (1ULL << PAGE_SHIFT)         // 65,536 B
#define MED_SLAB_PAGES    4U                           // 256 KiB for > 1024 B classes
#define MAX_POOL_GB       128ULL                       // Up to 128 GiB contiguous virtual window
#define MAX_PAGES         ((MAX_POOL_GB << 30) >> PAGE_SHIFT) // 2,097,152 pages
#define PAGE_BM_WORDS     (MAX_PAGES / 64)             // 32,768 words (256 KiB)
#define PAGE_BM_L1_WORDS  (PAGE_BM_WORDS / 64)         // 512 words

#define COMMIT_CHUNK_SHIFT 21ULL                       // 2 MiB lazy commit quantum
#define COMMIT_CHUNK_BYTES (1ULL << COMMIT_CHUNK_SHIFT)
#define COMMIT_PAGES_SHIFT (COMMIT_CHUNK_SHIFT - PAGE_SHIFT) // 5 (32 base pages / 2 MiB)
#define MAX_COMMIT_CHUNKS  ((MAX_POOL_GB << 30) >> COMMIT_CHUNK_SHIFT) // 65,536 chunks
#define COMMIT_BM_WORDS    (MAX_COMMIT_CHUNKS / 64)    // 1,024 words (8 KiB)

#define TRIM_WINDOW_CHUNKS 8U                          // 16 MiB per hold of the locks
#define TRIM_MIN_PAGES     4096U                       // 256 MiB
#define TRIM_STEP_PAGES    256U                        // 16 MiB

#define MAX_CLASSES       128
#define MAX_LUT_IDX       2053                         // (32832 + 15) >> 4
#define MAX_ARENAS        16384
#define ALIGNED_ARENAS    9                            // 128 B .. 32 KiB power-of-two slots
#define PC_TABLE_SIZE     131072                       // Power of 2
#define FUNC_ARENA_SIZE   32768U                       // Power of 2
#define WRAP_CACHE_SIZE   16384
#define OS_INIT_CAP       16384U
#define OS_TOMBSTONE      ((void *)(uintptr_t)1)

#define KIND_FREE         0
#define KIND_SLAB_HEAD    1
#define KIND_SLAB_TAIL    2
#define KIND_LARGE_HEAD   3
#define KIND_LARGE_TAIL   4

typedef struct {
    uint64_t *bm;             // KIND_SLAB_HEAD: bitmap of the free slots
    uint32_t  head_page;      // head page index for SLAB_TAIL / LARGE_TAIL
    uint32_t  free_count;     // KIND_SLAB_HEAD: free slots; KIND_LARGE_HEAD: span npages
    uint32_t  num_slots;      // KIND_SLAB_HEAD: total slots in slab
    uint32_t  heap_pos;       // index in Arena::avail_heap (0xFFFFFFFF if not in heap)
    uint16_t  base_bias;      // 64B-multiple cache-set color offset
    uint16_t  hint_word;      // first potentially non-zero bitmap word
    uint16_t  arena_id;       // owning Arena index
    uint8_t   slab_pages;     // 1..32 pages
    uint8_t   kind;           // KIND_FREE..KIND_LARGE_TAIL
} PageMeta;
FA_STATIC_ASSERT(sizeof(PageMeta) == 32, page_meta_32_bytes);

#ifdef _MSC_VER
typedef __declspec(align(64)) struct Arena_s {
#else
typedef struct __attribute__((aligned(64))) Arena_s {
#endif
    volatile int32_t lock;
    uint32_t  slot_size;
    uint64_t  magic_mul;
    uint32_t *avail_heap;     // binary min-heap of PageMeta indices ordered by physical page
    uint32_t  avail_len;
    uint32_t  slabs;          // live slabs of the arena
    volatile uint32_t live_pages;
    uint32_t  peak_pages;
    uint32_t  cur_pidx;       // slab of the previous allocation
    uint32_t  cur_slot;
    uintptr_t caller_pc;
    uint16_t  color_seq;
    uint8_t   slabs_minted;   // saturates at 5, only the geometric slab growth reads it
    uint8_t   base_class;
    uint8_t   min_slab_pages;
    uint8_t   is_nursery;
    uint8_t   no_color;
    uint8_t   heap_lg;        // avail_heap holds 1 << heap_lg entries
} Arena;
FA_STATIC_ASSERT(sizeof(Arena) == 64, arena_64_bytes);

typedef struct {
    volatile uint64_t key;    // ((uint64_t)(bclass + 1) << 48) | (pc & 0xFFFFFFFFFFFF)
    volatile uint32_t hits;
    volatile uint16_t arena_id; // 0xFFFF until promoted
} PcSite;

// Maps a function and size class to the arena that its promoted sites share
typedef struct {
    uint64_t key;
    uint16_t arena_id;
} FuncArenaEntry;

typedef struct {
    uint64_t key;
    uint16_t arena_id;
} TlsPcEntry;

#define TLS_PC_CACHE_SIZE 128
static FA_TLS TlsPcEntry tls_pc_cache[TLS_PC_CACHE_SIZE];

// Lock-free per-arena TLS magazine for worker threads only (!tls_is_main)
#define WTLS_BUCKETS 64
#define WTLS_DEPTH   16
typedef struct {
    uint16_t arena_id;
    uint16_t count;
    void    *ptrs[WTLS_DEPTH];
} WtlsBucket;
typedef struct WtlsCache {
    WtlsBucket        b[WTLS_BUCKETS];
    struct WtlsCache *next_free;
} WtlsCache;

#define WTLS_EXITED ((WtlsCache *)(uintptr_t)1)

static FA_TLS int        tls_is_main;
static FA_TLS WtlsCache *tls_wtls_ptr;
#ifdef FA_TLS_GET
  #define tls_pc_cache FA_TLS_GET(tls_pc_cache)
  #define tls_is_main  FA_TLS_GET(tls_is_main)
  #define tls_wtls_ptr FA_TLS_GET(tls_wtls_ptr)
#endif
static WtlsCache        *wtls_free_list;

// Packed single-word atomic entry:
// bit 63 = valid, bits [62:56] = flags (bit 56 = is_wrapper), bits [55:48] = qword_delta, bits [47:0] = pc
static FA_ALIGNED(64) volatile uint64_t wrap_cache[WRAP_CACHE_SIZE];
static volatile uint32_t stat_wrap_misses;

#define OS_SLAB_BINS (MAX_CLASSES + ALIGNED_ARENAS)

typedef struct OsSlab {
    uint8_t       *base;
    struct OsSlab *prev;
    struct OsSlab *next;
    uint32_t       slot_size;
    uint16_t       num_slots;
    uint16_t       free_count;
    uint16_t       hint_word;
    uint16_t       bin_idx;
    uint64_t       bm[128]; // covers up to 8192 slots (64 KiB / 8 B)
} OsSlab;

typedef struct {
    void   *base;
    void   *user_ptr;
    size_t  usable;
    OsSlab *slab;
} OsAllocEntry;

// Layout of ControlBehaviorManager as it was decoded from the program, for FA_CB_OPT
typedef struct {
    uintptr_t *slot;            // vtable entry of the update function
    uintptr_t  finish_addr;
    uint32_t   begin_off;
    uint32_t   end_off;
    uint32_t   tick_off;
    uint32_t   mt_out_off;
    uint32_t   mt_stride;
    uint32_t   atomic_off;
    uint32_t   vt_idx;
    int32_t    goocb_delta;
    uint32_t   goocb_red_off;
    uint32_t   goocb_grn_off;
    uint32_t   goocb_state_off; // optional prefetch target only, zero if unknown
    int        valid;
    int        goocb_valid;
} FaCbmInfo;

// Discovered layout of ElectricSourceGroup & ElectricNetworkManager for FA_EN_OPT / FA_EN_SPARSE / FA_EN_WINDOW
typedef struct {
    uintptr_t  gd_addr;
    uintptr_t  ud_addr;
    uintptr_t  enm_update_addr;
    uintptr_t *enm_vtable_slot;
    uintptr_t  get_prod_demand_addr;
    uintptr_t  use_prod_demand_addr;
    uintptr_t  stats_add_fn;
    uint32_t   gd_len;
    uint32_t   ud_len;
    uint32_t   enm_len;
    uint32_t   drain_applied_off;
    uint32_t   drain_off;
    uint32_t   var_buf_off;
    uint32_t   limit_off;
    uint32_t   sources_beg_off;
    uint32_t   sources_end_off;
    uint32_t   demand_total_off;
    uint32_t   src_buf_off;
    uint32_t   src_stride;
    uint32_t   stats_id_off;
    // ElectricNetworkManager / ElectricNetwork / ElectricSubNetwork window walk fields
    uint32_t   mgr_busy_off;
    uint32_t   mgr_nets_off;
    uint32_t   net_subs_off;
    int32_t    sub_node_delta;
    uint32_t   sub_grps_beg_off;
    uint32_t   sub_grps_end_off;
    uint32_t   sub_parent_off;
    uint32_t   node_parent_off;
    uint32_t   grp_subs_beg_off;
    uint32_t   grp_subs_end_off;
    uint32_t   grp_prio_off;
    uint32_t   prio_max;
    uint32_t   prio_gd_mask;
    uint32_t   prio_nocall_mask;
    int        valid;
    int        enm_valid;
    int        win_valid;
} FaEnInfo;

// Discovered EntityOrderList::update info for FA_EOL_OPT
enum {
    EOL_IDX_INSERTER   = 0,
    EOL_IDX_ASSEMBLER  = 1,
    EOL_IDX_FURNACE    = 2,
    EOL_IDX_LAB        = 3,
    EOL_IDX_ASTEROID   = 4,
    EOL_IDX_PROJECTILE = 5,
    EOL_IDX_ACOLL      = 6,
    EOL_IDX_RADAR      = 7,
    EOL_NUM_BRIDGES    = 8
};

typedef struct {
    uintptr_t addr;
    uint32_t  func_len;
    uintptr_t lab_helper_addr;
    uint32_t  lab_helper_len;
    uintptr_t ast_helper_addr;
    uint32_t  ast_helper_len;
    int       valid;
} FaEolInfo;

typedef struct {
    uint32_t pos_x_off;
    uint32_t pos_y_off;
    uint32_t unit_num_off;
    uint8_t  valid;
    uint8_t  ins_tgt_valid;
} FaEolPosInfo;

typedef struct {
    uintptr_t inserter_upd;
    uintptr_t crafting_upd;
    uintptr_t lab_upd;
    uintptr_t lab_perf;
    uintptr_t asteroid_upd;
    uintptr_t ast_check_fn;
    uintptr_t projectile_upd;
    uintptr_t acoll_upd;
    uintptr_t radar_upd;
} FaEolSyms;

// Discovered Util::mortonIndex leaf function for FA_RADAR_OPT
typedef struct {
    uintptr_t addr;
    uint32_t  func_len;
    uintptr_t table_addr;
    int       valid;
} FaRadarInfo;

// Discovered Radar::scanSector mid-function hook info for FA_RADAR_SCAN
typedef struct {
    uintptr_t addr;
    uint32_t  func_len;
    uintptr_t hook_addr;
    uint32_t  hook_len;
    uintptr_t resume_addr;
    uintptr_t selected_exit;
    uintptr_t missing_exit;
    uint32_t  sel_len;
    uint32_t  miss_len;
    uintptr_t sel_resume;
    uintptr_t miss_resume;
    uint32_t  radar_slot;
    uint32_t  chart_slot;
    uint32_t  radius_slot;
    uint32_t  sel_slot;
    uint32_t  miss_slot;
    uint32_t  ent_surf_off;
    uint32_t  surf_idx_off;
    uint32_t  surf_mgs_off;
    uint32_t  mgs_w_off;
    uint32_t  mgs_h_off;
    uint32_t  chart_req_beg_off;
    uint32_t  chart_req_end_off;
    uint32_t  chart_cols_off;
    uint32_t  chart_xlo_off;
    uint32_t  chart_xhi_off;
    uintptr_t req_chunk_addr;
    uint8_t   hook_orig[32];
    uint8_t   sel_orig[32];
    uint8_t   miss_orig[32];
    int       valid;
    int       diag_valid;
} FaRadarScanInfo;

static uint8_t          *pool_base;
static volatile uint64_t pool_size;
static volatile uint64_t pool_large_bytes;
static volatile uint64_t pool_huge_1g_bytes;
static volatile uint64_t pool_large_2m_bytes;
static volatile uint64_t pool_4k_commit_bytes;
static size_t            pool_large_budget;
static size_t            pool_placeholder_off;
static int               pool_uses_placeholders;
static volatile int32_t  slice_state[MAX_POOL_GB]; // 0=candidate, 2=ready, 3=quarantined
static volatile uint64_t sub_quarantine_bm[(MAX_POOL_GB * 4) / 64]; // 1 bit per 256 MiB sub-slice
static uint64_t          slice_fenced_bm[MAX_POOL_GB / 64];         // protected by pool_lock
static uint64_t          sub_fenced_bm[(MAX_POOL_GB * 4) / 64];     // protected by pool_lock
static int               pool_huge_1g_failed;
static int               pool_large_2m_failed;
static volatile int32_t  huge_lock;
static uint32_t          pool_total_pages;
static volatile uint32_t pool_high_water;
static volatile uint32_t pool_live_pages;
static volatile uint32_t pool_peak_pages;
static volatile int32_t  pool_has_large_pages;
static volatile int32_t  pool_lock;
static uintptr_t         exe_base;
static size_t            exe_image_size;
static uintptr_t         exe_x_start[4];
static uintptr_t         exe_x_end[4];
static int               exe_x_count;
static const RUNTIME_FUNCTION *exe_funcs;    // exception directory, sorted by address
static uint32_t          exe_func_count;
static HANDLE            process_heap;

// Global free 64 KiB page bitmap (bit 1 = free, bit 0 = allocated)
static uint64_t          page_bm_l2[PAGE_BM_WORDS];
static uint64_t          page_bm_l1[PAGE_BM_L1_WORDS];
static volatile uint64_t commit_bm[COMMIT_BM_WORDS];
static uint64_t          small_commit_bm[COMMIT_BM_WORDS]; // chunks of 4 KiB pages, protected by huge_lock
static uint32_t          pool_trim_peak; // most live pages since the last trim, protected by pool_lock
static uint32_t          pool_trim_last; // live pages at the last trim, plus one
static volatile uint32_t large_color_seq;

// Metadata bump pool (16 MiB 2 MiB-large-page prefix + 128 MiB reserved overflow) + size-segregated free lists
#define META_LP_BYTES    (16ULL << 20)
#define META_POOL_BYTES  (128ULL << 20)
#define META_BUCKETS     11
static uint8_t          *meta_lp_pool;
static volatile uint64_t meta_lp_bump;
static uint8_t          *meta_pool;
static volatile uint64_t meta_bump;
static size_t            meta_committed;
static volatile int32_t  meta_lock;
static void             *meta_freelists[META_BUCKETS];

static PageMeta         *page_metas;
static Arena             arenas[MAX_ARENAS];
static uint32_t          num_classes;
static uint32_t          class_slots[MAX_CLASSES];
static uint16_t          nursery_arena[MAX_CLASSES];
static uint16_t          first_aligned_arena; // first of ALIGNED_ARENAS consecutive arenas
static volatile uint16_t next_arena;
static uint8_t           size_lut[MAX_LUT_IDX + 1];
static uint8_t           class_8b = 0xFF;

static PcSite           *pc_table;
static FuncArenaEntry   *func_arena_table; // accessed under pc_lock
static volatile int32_t  pc_lock;

static FaCbmInfo         fa_cbm;
static int               cb_detour_active;
static int               cb_write_active;

static FaEnInfo          fa_en;
static int               en_detour_active;
static int               en_lazy_active;
static int               en_sparse_active;
static int               en_window_par_active;

static FaEolInfo         fa_eol;
static FaEolSyms         fa_eol_syms;
static FaEolPosInfo      fa_eol_pos;
static int               eol_opt_count;
static int               eol_sort_active;

static FaRadarInfo       fa_radar;
static int               radar_opt_active;

static FaRadarScanInfo   fa_radar_scan;
static int               radar_scan_active;

static OsAllocEntry     *os_table;
static uint32_t          os_cap;
static volatile uint32_t os_count;
static uint32_t          os_used;
static volatile int32_t  os_lock;
static OsSlab           *os_partial_bins[OS_SLAB_BINS];
static volatile uint32_t os_slab_count;
static volatile uint32_t os_filter[1024];

// Runtime configuration flags (matching Linux defaults)
static int               cfg_pool_gb      = 0;  // 0 = auto, >0 = target GiB of huge/large pages, -1 = disable
static int               cfg_lazy         = 1;  // 1 = lazy 1 GiB slice commitment on demand, 0 = upfront
static int               cfg_unwrap       = 1;
static int               cfg_promote      = 32;
static int               cfg_pc_shift     = 8;
static int               cfg_geom_slab    = 2;
static int               cfg_full_recycle = 1;
static int               cfg_recycle_hyst = 1;
static int               cfg_wtls         = 1;
static int               cfg_color        = 1;
static int               cfg_odd64        = 1;
static int               cfg_align64      = 1;
static int               cfg_slack_col    = 1;
static int               cfg_color_kb     = 4;
static int               cfg_even_color   = 1;
static int               cfg_a48          = 0;
static int               cfg_a600         = 1;
static int               cfg_allow_8b     = 0;
static int               cfg_tight_big    = 0;
static int               cfg_next_fit     = 1;  // keep filling the previous slab in slot order
static int               cfg_sym          = 1;  // group promoted sites by the function around them
static int               cfg_trim         = 1;  // give idle 4 KiB pages back to Windows
static int               cfg_cb_opt       = 0;  // 0=off, 1=prefetch T0, 2=prefetch NTA+T0, 3=batches only
static int               cfg_cb_prefetchw = 1;  // mode 2 state hint, subject to CPU and layout checks
static int               cfg_cb_batch     = 64; // 8..128
static int               cfg_cb_d1        = 16;
static int               cfg_cb_d2        = 10;
static int               cfg_cb_d3        = 4;
#ifndef FA_DEFAULT_RELAXED
#define FA_DEFAULT_RELAXED 0
#endif

static int cfg_repack, repack_active;
static uint64_t repack_moved, repack_bytes;
static int               cfg_pack_21;
static uint32_t          refused_promotions;
static int               cfg_all_opt      = 0;
static int               cfg_relaxed      = 0;
static int               cfg_en_lazy, cfg_en_lazy_min;
static int               cfg_en_opt       = 0;
static int               cfg_en_sparse    = 0;
static int               cfg_en_sparse_thresh = 25;
static int               cfg_en_window    = 0;
static int               cfg_en_window_min = 4096;
static int               cfg_eol_opt      = 0;
static int               cfg_eol_win;
static int               cfg_eol_mask     = 0;
static int               cfg_eol_sort     = 0;
static int               cfg_eol_sort_period = 64;
static int               cfg_radar_opt    = 0;
static int               cfg_radar_scan   = 0;
static int               cfg_stats        = 0;
static int               cfg_stats_log    = 0;
#define FA_STATS_ANY    (cfg_stats > 0 || cfg_stats_log)
#define FA_STATS_DETAIL (cfg_stats >= 2 || cfg_stats_log)
static volatile int32_t  init_state       = 0;
static volatile int32_t  main_thread_claimed = 0;
static HMODULE           self_hmod        = NULL;

#ifdef FA_TESTING
static int               test_fail_huge   = 0;  // 1 fails Huge/Large page alloc, 2 also fails placeholder restore
#define TEST_FAIL_HUGE    (test_fail_huge >= 1)
#define TEST_FAIL_RESTORE (test_fail_huge >= 2)
#else
#define TEST_FAIL_HUGE    0
#define TEST_FAIL_RESTORE 0
#endif

// Dynamic Win10 1803+ API pointer (resolved via GetModuleHandleA("kernelbase.dll"))
typedef PVOID (WINAPI *PFN_VirtualAlloc2)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, PVOID, ULONG);
static PFN_VirtualAlloc2  pVirtualAlloc2;

// Original hooked Win32/CRT function pointers (for passthrough of pre-hook allocations)
typedef LPVOID (WINAPI *PFN_HeapAlloc)(HANDLE, DWORD, SIZE_T);
typedef LPVOID (WINAPI *PFN_HeapReAlloc)(HANDLE, DWORD, LPVOID, SIZE_T);
typedef BOOL   (WINAPI *PFN_HeapFree)(HANDLE, DWORD, LPVOID);
typedef SIZE_T (WINAPI *PFN_HeapSize)(HANDLE, DWORD, LPCVOID);
typedef void  *(__cdecl *PFN_malloc)(size_t);
typedef void  *(__cdecl *PFN_calloc)(size_t, size_t);
typedef void  *(__cdecl *PFN_realloc)(void *, size_t);
typedef void   (__cdecl *PFN_free)(void *);
typedef size_t (__cdecl *PFN_msize)(void *);
typedef void  *(__cdecl *PFN_recalloc)(void *, size_t, size_t);
typedef void  *(__cdecl *PFN_expand)(void *, size_t);
typedef void   (__cdecl *PFN_delete_sized)(void *, size_t);

static PFN_HeapAlloc            orig_HeapAlloc;
static PFN_HeapReAlloc          orig_HeapReAlloc;
static PFN_HeapFree             orig_HeapFree;
static PFN_HeapSize             orig_HeapSize;
static PFN_malloc               orig_malloc;
static PFN_malloc               orig_new;
static PFN_calloc               orig_calloc;
static PFN_realloc              orig_realloc;
static PFN_free                 orig_free;
static PFN_free                 orig_delete;
static PFN_delete_sized         orig_delete_sized;
static PFN_msize                orig_msize;
static PFN_recalloc             orig_recalloc;
static PFN_expand               orig_expand;

FA_INLINE uint64_t hash64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return k;
}

typedef int *(__cdecl *PFN_errno)(void);
static PFN_errno p_ucrt_errno;

FA_INLINE void fa_set_errno(int err) {
    errno = err;
    if (p_ucrt_errno) {
        int *ue = p_ucrt_errno();
        if (ue && ue != &errno) *ue = err;
    }
}

FA_INLINE void fa_save_errno(int *out_local, int *out_ucrt, int *out_has_ucrt) {
    *out_local = errno;
    *out_has_ucrt = 0;
    *out_ucrt = 0;
    if (p_ucrt_errno) {
        int *ue = p_ucrt_errno();
        if (ue && ue != &errno) {
            *out_ucrt = *ue;
            *out_has_ucrt = 1;
        }
    }
}

FA_INLINE void fa_restore_errno(int saved_local, int saved_ucrt, int has_ucrt) {
    errno = saved_local;
    if (has_ucrt && p_ucrt_errno) {
        int *ue = p_ucrt_errno();
        if (ue && ue != &errno) *ue = saved_ucrt;
    }
}

static int parse_int(const char *s) {
    int neg = 0;
    uint64_t val = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') { s++; }
    while (*s >= '0' && *s <= '9') {
        val = val * 10ULL + (uint64_t)(*s - '0');
        if (val > 0x7FFFFFFFULL) val = 0x7FFFFFFFULL;
        s++;
    }
    return neg ? -(int)val : (int)val;
}

static int streq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return (*a == '\0' && *b == '\0');
}

static int starts_with_ci(const char *s, const char *prefix) {
    while (*prefix) {
        char a = *s++, b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static int env_flag(const char *name, int def) {
    char buf[64];
    DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return def;
    return parse_int(buf);
}

static void write_stderr_raw(const char *s, size_t len) {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, s, (DWORD)len, &written, NULL);
    }
    OutputDebugStringA(s);
}

FA_INLINE int meta_bucket(size_t bytes) {
    if (bytes <= 64ULL) return 0;
    uint32_t lg = 64U - fa_clz64(bytes - 1ULL);
    return (lg <= 6U) ? 0 : (int)(lg - 6U);
}

static void *meta_alloc(size_t bytes) {
    if (bytes > (64ULL << 10)) {
        size_t rsz = (bytes + 4095ULL) & ~4095ULL;
        DWORD saved_err = GetLastError();
        void *p = VirtualAlloc(NULL, rsz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) SetLastError(saved_err);
        return p;
    }
    int bk = meta_bucket(bytes);
    size_t bsz = 64ULL << bk;

    if (!fa_lock(&meta_lock)) return NULL;
    void *fl = meta_freelists[bk];
    if (fl) {
        meta_freelists[bk] = *(void **)fl;
        fa_unlock(&meta_lock);
        return fl;
    }
    if (meta_lp_pool && meta_lp_bump + bsz <= META_LP_BYTES) {
        void *p = meta_lp_pool + meta_lp_bump;
        fa_atomic_store_u64(&meta_lp_bump, meta_lp_bump + bsz);
        fa_unlock(&meta_lock);
        return p;
    }
    if (meta_pool && meta_bump + bsz <= META_POOL_BYTES) {
        if (meta_bump + bsz > meta_committed) {
            size_t need = ((meta_bump + bsz) + (2ULL << 20) - 1ULL) & ~((2ULL << 20) - 1ULL);
            if (need > META_POOL_BYTES) need = META_POOL_BYTES;
            DWORD saved_err = GetLastError();
            void *cp = VirtualAlloc(meta_pool + meta_committed, need - meta_committed, MEM_COMMIT, PAGE_READWRITE);
            SetLastError(saved_err);
            if (!cp) {
                fa_unlock(&meta_lock);
                return NULL;
            }
            meta_committed = need;
        }
        void *p = meta_pool + meta_bump;
        fa_atomic_store_u64(&meta_bump, meta_bump + bsz);
        fa_unlock(&meta_lock);
        return p;
    }
    fa_unlock(&meta_lock);
    DWORD saved_err = GetLastError();
    void *p = VirtualAlloc(NULL, bsz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p) SetLastError(saved_err);
    return p;
}

static void meta_free(void *p, size_t bytes) {
    if (!p || bytes == 0) return;
    if (bytes > (64ULL << 10)) {
        DWORD saved_err = GetLastError();
        VirtualFree(p, 0, MEM_RELEASE);
        SetLastError(saved_err);
        return;
    }
    int bk = meta_bucket(bytes);
    if (!fa_lock(&meta_lock)) return;
    *(void **)p = meta_freelists[bk];
    meta_freelists[bk] = p;
    fa_unlock(&meta_lock);
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm);
static void patch_iat_entry(void **slot, void *replacement, void **save_orig);
static void install_en_detours(void);
static void fa_en_sparse_format_stats(char *buf, size_t cap);
static void fa_en_window_format_stats(char *buf, size_t cap);
static void fa_en_window_shutdown(void);
static void install_eol_opt_detours(void);
static void install_radar_detour(void);
static void fa_radar_format_stats(char *buf, size_t cap);
static void install_radar_scan_detour(void);
static void fa_radar_scan_format_stats(char *buf, size_t cap);

#endif
