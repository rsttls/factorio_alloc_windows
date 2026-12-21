// ============================================================================
// factorio_alloc_windows.c — Standalone Windows x64 Allocator for Factorio
//
// Port of factorio_alloc.c (Linux LD_PRELOAD) to Windows x64 (MSVC / Clang-CL /
// MinGW-w64) with full feature parity:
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
// - Call-site promotion (up to 8192 arenas) + 256 B PC locality bucketing
//   (FA_PC_SHIFT=8) + 2 KiB TLS lookaside cache
// - Exact binary min-heap per arena + lowest-bit bitmap compaction +
//   next-fit within the current slab (FA_NEXT_FIT) +
//   single-slab recycle hysteresis (FA_RECYCLE_HYST=1)
// - Lock-free 64 x 16 per-arena TLS magazine for worker threads only
//   (flushed automatically in DllMain DLL_THREAD_DETACH)
// - 64B cache-line alignment (>= 240 B) + odd-64B anti-aliasing (>= 512 B) +
//   4 KiB L1d coloring on even-64B / small slabs
// - Automatic PE IAT hooking of factorio.exe for BOTH static /MT CRT
//   (HeapAlloc/HeapReAlloc/HeapFree/HeapSize) and dynamic /MD CRT (ucrtbase)
// - Optional built-in version.dll drop-in proxy (-DFA_PROXY_VERSION) so you
//   can drop version.dll straight into Factorio\bin\x64\ with no injector!
//
// Building (zero external dependencies — links only kernel32.dll):
//   1) Drop-in version.dll proxy (MSVC x64 Native Tools Command Prompt):
//        cl /O2 /GL /MT /LD /DFA_PROXY_VERSION factorio_alloc_windows.c /Fe:version.dll
//      (MinGW-w64):
//        x86_64-w64-mingw32-gcc -O3 -march=native -Wall -Wextra -shared -DFA_PROXY_VERSION factorio_alloc_windows.c -o version.dll
//
//   2) Standalone injectable DLL (omit -DFA_PROXY_VERSION):
//        cl /O2 /GL /MT /LD factorio_alloc_windows.c /Fe:factorio_alloc.dll
// ============================================================================

#ifndef _WIN64
#error "factorio_alloc_windows.c targets 64-bit Windows (x86_64) only."
#endif

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

// Prevent any <winver.h> dllimport declarations from colliding with our
// dllexport proxy definitions when building -DFA_PROXY_VERSION.
#ifdef FA_PROXY_VERSION
  #define GetFileVersionInfoA        __fa_sdk_GetFileVersionInfoA
  #define GetFileVersionInfoW        __fa_sdk_GetFileVersionInfoW
  #define GetFileVersionInfoExA      __fa_sdk_GetFileVersionInfoExA
  #define GetFileVersionInfoExW      __fa_sdk_GetFileVersionInfoExW
  #define GetFileVersionInfoSizeA    __fa_sdk_GetFileVersionInfoSizeA
  #define GetFileVersionInfoSizeW    __fa_sdk_GetFileVersionInfoSizeW
  #define GetFileVersionInfoSizeExA  __fa_sdk_GetFileVersionInfoSizeExA
  #define GetFileVersionInfoSizeExW  __fa_sdk_GetFileVersionInfoSizeExW
  #define GetFileVersionInfoByHandle __fa_sdk_GetFileVersionInfoByHandle
  #define VerFindFileA               __fa_sdk_VerFindFileA
  #define VerFindFileW               __fa_sdk_VerFindFileW
  #define VerInstallFileA            __fa_sdk_VerInstallFileA
  #define VerInstallFileW            __fa_sdk_VerInstallFileW
  #define VerLanguageNameA           __fa_sdk_VerLanguageNameA
  #define VerLanguageNameW           __fa_sdk_VerLanguageNameW
  #define VerQueryValueA             __fa_sdk_VerQueryValueA
  #define VerQueryValueW             __fa_sdk_VerQueryValueW
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winnt.h>

#ifdef FA_PROXY_VERSION
  #undef GetFileVersionInfoA
  #undef GetFileVersionInfoW
  #undef GetFileVersionInfoExA
  #undef GetFileVersionInfoExW
  #undef GetFileVersionInfoSizeA
  #undef GetFileVersionInfoSizeW
  #undef GetFileVersionInfoSizeExA
  #undef GetFileVersionInfoSizeExW
  #undef GetFileVersionInfoByHandle
  #undef VerFindFileA
  #undef VerFindFileW
  #undef VerInstallFileA
  #undef VerInstallFileW
  #undef VerLanguageNameA
  #undef VerLanguageNameW
  #undef VerQueryValueA
  #undef VerQueryValueW
#endif

#include <stdint.h>
#include <stddef.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

// Fallback definitions for older Windows SDK / MinGW-w64 headers
#ifndef MEM_LARGE_PAGES
#define MEM_LARGE_PAGES            0x20000000UL
#endif
#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER    0x00040000UL
#endif
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER    0x00004000UL
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER   0x00000002UL
#endif
#ifndef SEC_LARGE_PAGES
#define SEC_LARGE_PAGES            0x80000000UL
#endif
#ifndef HEAP_ZERO_MEMORY
#define HEAP_ZERO_MEMORY           0x00000008UL
#endif
#ifndef HEAP_REALLOC_IN_PLACE_ONLY
#define HEAP_REALLOC_IN_PLACE_ONLY 0x00000010UL
#endif
#ifndef HEAP_GENERATE_EXCEPTIONS
#define HEAP_GENERATE_EXCEPTIONS   0x00000004UL
#endif
#ifndef STATUS_NO_MEMORY
#define STATUS_NO_MEMORY           ((DWORD)0xC0000017UL)
#endif

// Compiler portability macros (MSVC vs Clang-CL vs MinGW-w64 GCC)
#ifdef _MSC_VER
  #define FA_INLINE        static __forceinline
  #define FA_NOINLINE      __declspec(noinline)
  #define FA_ALIGNED(n)    __declspec(align(n))
  #define FA_TLS           __declspec(thread)
  #define FA_LIKELY(x)     (x)
  #define FA_UNLIKELY(x)   (x)
  #define FA_PAUSE()       _mm_pause()
  #define FA_EXPORT        __declspec(dllexport)
  #define FA_HOOK_FN       FA_NOINLINE
#else
  // GCC inlines nothing that may use AVX into the hooks, which are built without it
  #define FA_INLINE        static inline __attribute__((always_inline, target("no-avx")))
  #define FA_NOINLINE      __attribute__((noinline))
  #define FA_ALIGNED(n)    __attribute__((aligned(n)))
  #define FA_LIKELY(x)     __builtin_expect(!!(x), 1)
  #define FA_UNLIKELY(x)   __builtin_expect(!!(x), 0)
  #define FA_PAUSE()       __builtin_ia32_pause()
  #define FA_EXPORT        __declspec(dllexport)
  #if defined(__GNUC__) && !defined(__clang__)
    #define FA_HOOK_FN     FA_NOINLINE __attribute__((optimize("no-omit-frame-pointer"), target("no-avx")))
    // Before version 16 GCC gets __thread variables from calloc, and calloc ends in the hooks.
    // This reads the TLS block of the loader directly, like the code of the other compilers.
    #define FA_TLS         __attribute__((section(".tls$"), used))
    #define FA_TLS_GET(v)  (*(__typeof__(v) *)(fa_tls_block() + (uintptr_t)&(v) - \
                                               (uintptr_t)_tls_used.StartAddressOfRawData))
    extern ULONG _tls_index;
    extern const IMAGE_TLS_DIRECTORY64 _tls_used;
    FA_INLINE uintptr_t fa_tls_block(void) {
        uintptr_t block;
        __asm__("movq %%gs:0x58, %0\n\tmovq (%0,%1,8), %0" : "=&r"(block) : "r"((uintptr_t)_tls_index));
        return block;
    }
  #else
    #define FA_HOOK_FN     FA_NOINLINE __attribute__((target("no-avx")))
    #define FA_TLS         __thread
  #endif
#endif

#define FA_STATIC_ASSERT(cond, name) typedef char fa_static_assert_##name[(cond) ? 1 : -1]

// ============================================================================
// Portable Atomic & Bit-Scan Primitives (x86_64 TSO)
// ============================================================================
FA_INLINE uint32_t fa_ctz64(uint64_t x) {
#ifdef _MSC_VER
    unsigned long idx = 0;
    _BitScanForward64(&idx, x);
    return (uint32_t)idx;
#else
    return (uint32_t)__builtin_ctzll(x);
#endif
}

FA_INLINE uint32_t fa_clz64(uint64_t x) {
#ifdef _MSC_VER
    unsigned long idx = 0;
    _BitScanReverse64(&idx, x);
    return 63U - (uint32_t)idx;
#else
    return (uint32_t)__builtin_clzll(x);
#endif
}

FA_INLINE uint8_t fa_atomic_load_u8(volatile uint8_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    uint8_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

FA_INLINE void fa_atomic_store_u8(volatile uint8_t *p, uint8_t v) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    *p = v;
    _ReadWriteBarrier();
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

FA_INLINE int32_t fa_atomic_load_i32(volatile int32_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    int32_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

FA_INLINE int32_t fa_atomic_load_i32_relaxed(volatile int32_t *p) {
#ifdef _MSC_VER
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

FA_INLINE void fa_atomic_store_i32(volatile int32_t *p, int32_t v) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    *p = v;
    _ReadWriteBarrier();
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

FA_INLINE int32_t fa_atomic_xchg_i32(volatile int32_t *p, int32_t v) {
#ifdef _MSC_VER
    return (int32_t)_InterlockedExchange((volatile long *)p, (long)v);
#else
    return __atomic_exchange_n(p, v, __ATOMIC_ACQ_REL);
#endif
}

FA_INLINE int fa_atomic_cas_i32(volatile int32_t *p, int32_t expected, int32_t desired) {
#ifdef _MSC_VER
    return _InterlockedCompareExchange((volatile long *)p, (long)desired, (long)expected) == (long)expected;
#else
    return __atomic_compare_exchange_n(p, &expected, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#endif
}

FA_INLINE uint16_t fa_atomic_load_u16(volatile uint16_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    uint16_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

FA_INLINE void fa_atomic_store_u16(volatile uint16_t *p, uint16_t v) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    *p = v;
    _ReadWriteBarrier();
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

FA_INLINE uint32_t fa_atomic_load_u32(volatile uint32_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    uint32_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

FA_INLINE void fa_atomic_store_u32(volatile uint32_t *p, uint32_t v) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    *p = v;
    _ReadWriteBarrier();
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

FA_INLINE uint32_t fa_atomic_fetch_add_u32(volatile uint32_t *p, uint32_t add) {
#ifdef _MSC_VER
    return (uint32_t)_InterlockedExchangeAdd((volatile long *)p, (long)add);
#else
    return __atomic_fetch_add(p, add, __ATOMIC_RELAXED);
#endif
}

FA_INLINE uint64_t fa_atomic_load_u64(volatile uint64_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    uint64_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

FA_INLINE void fa_atomic_store_u64(volatile uint64_t *p, uint64_t v) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    *p = v;
    _ReadWriteBarrier();
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

FA_INLINE uint64_t fa_atomic_fetch_add_u64(volatile uint64_t *p, uint64_t add) {
#ifdef _MSC_VER
    return (uint64_t)_InterlockedExchangeAdd64((volatile long long *)p, (long long)add);
#else
    return __atomic_fetch_add(p, add, __ATOMIC_RELAXED);
#endif
}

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
    if (pRtlWaitOnAddress) {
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

#define MAX_CLASSES       128
#define MAX_LUT_IDX       2053                         // (32832 + 15) >> 4
#define MAX_ARENAS        8192
#define PC_TABLE_SIZE     131072                       // Power of 2
#define WRAP_CACHE_SIZE   16384
#define OS_INIT_CAP       16384U
#define OS_TOMBSTONE      ((void *)(uintptr_t)1)

#define KIND_FREE         0
#define KIND_SLAB_HEAD    1
#define KIND_SLAB_TAIL    2
#define KIND_LARGE_HEAD   3
#define KIND_LARGE_TAIL   4

typedef struct {
    uint64_t *bm;             // KIND_SLAB_HEAD: bitmap storage (bm[-1] holds bm_cap); preserved across reuse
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
    uint32_t  avail_cap;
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
} Arena;
FA_STATIC_ASSERT(sizeof(Arena) == 64, arena_64_bytes);

typedef struct {
    volatile uint64_t key;    // ((uint64_t)(bclass + 1) << 48) | (pc & 0xFFFFFFFFFFFF)
    volatile uint32_t hits;
    volatile uint16_t arena_id; // 0xFFFF until promoted
} PcSite;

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

#define OS_SLAB_BINS (MAX_CLASSES + 9)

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
static HANDLE            process_heap;

// Global free 64 KiB page bitmap (bit 1 = free, bit 0 = allocated)
static uint64_t          page_bm_l2[PAGE_BM_WORDS];
static uint64_t          page_bm_l1[PAGE_BM_L1_WORDS];
static volatile uint64_t commit_bm[COMMIT_BM_WORDS];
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
static volatile uint16_t aligned_arena_id[9]; // 128 B .. 32 KiB power-of-two aligned arenas
static volatile uint16_t next_arena;
static uint8_t           size_lut[MAX_LUT_IDX + 1];
static uint8_t           class_8b = 0xFF;

static PcSite           *pc_table;
static volatile int32_t  pc_lock;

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
static int               cfg_stats        = 0;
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
typedef void  *(__cdecl *PFN_aligned_malloc)(size_t, size_t);
typedef void  *(__cdecl *PFN_aligned_realloc)(void *, size_t, size_t);
typedef void  *(__cdecl *PFN_aligned_recalloc)(void *, size_t, size_t, size_t);
typedef void   (__cdecl *PFN_aligned_free)(void *);
typedef size_t (__cdecl *PFN_aligned_msize)(void *, size_t, size_t);
typedef void  *(__cdecl *PFN_new_aligned)(size_t, size_t);
typedef void   (__cdecl *PFN_delete_sized)(void *, size_t);
typedef void   (__cdecl *PFN_delete_sized_aligned)(void *, size_t, size_t);

static PFN_HeapAlloc            orig_HeapAlloc;
static PFN_HeapReAlloc          orig_HeapReAlloc;
static PFN_HeapFree             orig_HeapFree;
static PFN_HeapSize             orig_HeapSize;
static PFN_malloc               orig_malloc;
static PFN_malloc               orig_new;
static PFN_new_aligned          orig_new_aligned;
static PFN_calloc               orig_calloc;
static PFN_realloc              orig_realloc;
static PFN_free                 orig_free;
static PFN_free                 orig_delete;
static PFN_delete_sized         orig_delete_sized;
static PFN_delete_sized         orig_delete_aligned;
static PFN_delete_sized_aligned orig_delete_sized_aligned;
static PFN_msize                orig_msize;
static PFN_recalloc             orig_recalloc;
static PFN_expand               orig_expand;
static PFN_aligned_malloc       orig_aligned_malloc;
static PFN_aligned_realloc      orig_aligned_realloc;
static PFN_aligned_recalloc     orig_aligned_recalloc;
static PFN_aligned_free         orig_aligned_free;
static PFN_aligned_msize        orig_aligned_msize;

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

static void *meta_alloc(size_t bytes, size_t *actual_bytes) {
    if (bytes > (64ULL << 10)) {
        size_t rsz = (bytes + 4095ULL) & ~4095ULL;
        DWORD saved_err = GetLastError();
        void *p = VirtualAlloc(NULL, rsz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) SetLastError(saved_err);
        if (!p) return NULL;
        if (actual_bytes) *actual_bytes = rsz;
        return p;
    }
    int bk = meta_bucket(bytes);
    size_t bsz = 64ULL << bk;
    if (actual_bytes) *actual_bytes = bsz;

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

FA_INLINE int pc_in_exe_text(uintptr_t pc) {
    for (int i = 0; i < exe_x_count; i++) {
        if (pc >= exe_x_start[i] && pc + 3ULL <= exe_x_end[i]) {
            return 1;
        }
    }
    return 0;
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

    // Pattern 2: immediate epilogue (`add rsp, imm8` / `mov r64, [rsp+imm8]` / `pop r64` -> `ret`)
    const uint8_t *ep  = ins;
    const uint8_t *end = ins + func_rem;
    for (int steps = 0; steps < 8 && ep < end; steps++) {
        if (ep[0] == 0xc3) return 1;
        if (ep + 4 <= end && ep[0] == 0x48 && ep[1] == 0x83 && ep[2] == 0xc4) { // add rsp, imm8
            ep += 4;
        } else if (ep + 5 <= end && (ep[0] == 0x48 || ep[0] == 0x4c) && ep[1] == 0x8b &&
                   (ep[2] & 0xc7) == 0x44 && ep[3] == 0x24) { // mov r64, [rsp + disp8] (MSVC shadow restore)
            ep += 5;
        } else if (ep[0] >= 0x58 && ep[0] <= 0x5f && ep[0] != 0x5c) { // pop r64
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
        if (b0 != 0x48 && b0 != 0x4c && b0 != 0x41 && b0 != 0xc3 && (b0 < 0x58 || b0 > 0x5f)) {
            return 0;
        }
        if (b0 == 0x48) {
            if (!((ins[1] == 0x85 && ins[2] == 0xc0) ||
                  (ins[1] == 0x83 && ins[2] == 0xc4) ||
                  (ins[1] == 0x8b && (ins[2] & 0xc7) == 0x44))) {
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

    if (FA_UNLIKELY(cfg_stats)) {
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

#ifdef _MSC_VER
  #define FA_RESOLVE_CALLER(is_heap) resolve_caller_slot((uintptr_t *)_AddressOfReturnAddress(), (is_heap))
#else
  // On MinGW-w64 GCC/Clang, verify that the frame-pointer return slot matches __builtin_return_address(0)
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

// ============================================================================
// Global 64 KiB Free-Page Bitmap & Lazy 2 MiB Commit Manager
// ============================================================================
FA_INLINE void page_bm_clear_free(uint32_t p) {
    uint32_t w = p >> 6;
    uint32_t b = p & 63U;
    uint64_t nw = (page_bm_l2[w] &= ~(1ULL << b));
    if (nw == 0) {
        page_bm_l1[w >> 6] &= ~(1ULL << (w & 63U));
    }
}

static void page_bm_set_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        page_bm_l2[w] |= mask;
        page_bm_l1[w >> 6] |= (1ULL << (w & 63U));
        p += take;
    }
}

static void page_bm_clear_range(uint32_t p, uint32_t npages) {
    uint32_t end = p + npages;
    while (p < end) {
        uint32_t w = p >> 6;
        uint32_t b = p & 63U;
        uint32_t take = 64U - b;
        if (take > end - p) take = end - p;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        uint64_t nw = (page_bm_l2[w] &= ~mask);
        if (nw == 0) {
            page_bm_l1[w >> 6] &= ~(1ULL << (w & 63U));
        }
        p += take;
    }
}

static void commit_bm_set_range(uint32_t c_start, uint32_t c_cnt) {
    uint32_t c = c_start;
    uint32_t end = c_start + c_cnt;
    while (c < end) {
        uint32_t w = c >> 6;
        uint32_t b = c & 63U;
        uint32_t take = 64U - b;
        if (take > end - c) take = end - c;
        uint64_t mask = (take == 64U) ? ~0ULL : (((1ULL << take) - 1ULL) << b);
        uint64_t cur = fa_atomic_load_u64(&commit_bm[w]);
        fa_atomic_store_u64(&commit_bm[w], cur | mask);
        c += take;
    }
}

// ABI-exact Win10 1803+/1903+ VirtualAlloc2 extended parameter structs (SDK-independent)
typedef struct {
    PVOID  LowestStartingAddress;
    PVOID  HighestEndingAddress;
    SIZE_T Alignment;
} FA_MEM_ADDRESS_REQUIREMENTS;

typedef struct {
    uint64_t TypeAndReserved; // bits [7:0] = Type, [63:8] = 0
    union {
        uint64_t ULong64;
        PVOID    Pointer;
    };
} FA_MEM_EXTENDED_PARAMETER;
FA_STATIC_ASSERT(sizeof(FA_MEM_ADDRESS_REQUIREMENTS) == 24, mem_addr_req_24b);
FA_STATIC_ASSERT(sizeof(FA_MEM_EXTENDED_PARAMETER)   == 16, mem_ext_param_16b);

#define FA_MEM_EXT_PARAM_ADDR_REQ    1ULL
#define FA_MEM_EXT_PARAM_ATTR_FLAGS  5ULL
#define FA_MEM_NONPAGED_LARGE        0x00000008ULL
#define FA_MEM_NONPAGED_HUGE         0x00000010ULL

FA_INLINE int sub_is_quarantined(uint32_t sub_idx) {
    uint64_t w = fa_atomic_load_u64(&sub_quarantine_bm[sub_idx >> 6]);
    return (int)((w >> (sub_idx & 63U)) & 1ULL);
}

FA_INLINE int page_is_quarantined(uint32_t p) {
    if (fa_atomic_load_i32(&slice_state[p >> 14]) == 3) return 1;
    return sub_is_quarantined(p >> 12);
}

static void sub_quarantine_set(uint32_t sub_idx) {
    uint32_t w = sub_idx >> 6;
    uint64_t bit = 1ULL << (sub_idx & 63U);
    fa_atomic_store_u64(&sub_quarantine_bm[w], fa_atomic_load_u64(&sub_quarantine_bm[w]) | bit);
}

static void sub_quarantine_clear_4(uint32_t first_sub) {
    for (uint32_t k = 0; k < 4U; k++) {
        uint32_t sub_idx = first_sub + k;
        uint32_t w = sub_idx >> 6;
        uint64_t bit = 1ULL << (sub_idx & 63U);
        fa_atomic_store_u64(&sub_quarantine_bm[w], fa_atomic_load_u64(&sub_quarantine_bm[w]) & ~bit);
    }
}

// Must be called with pool_lock held
static void fence_quarantined_pages_locked(void) {
    uint32_t max_s = (pool_total_pages + (1U << 14) - 1U) >> 14;
    for (uint32_t s = 0; s < max_s; s++) {
        uint64_t sbit = 1ULL << (s & 63U);
        if ((slice_fenced_bm[s >> 6] & sbit) == 0 &&
            fa_atomic_load_i32(&slice_state[s]) == 3) {
            uint32_t sb = s << 14;
            uint32_t se = sb + (1U << 14);
            if (se > pool_total_pages) se = pool_total_pages;
            if (se > sb) page_bm_clear_range(sb, se - sb);
            slice_fenced_bm[s >> 6] |= sbit;
        }
    }
    uint32_t max_sub = (pool_total_pages + (1U << 12) - 1U) >> 12;
    for (uint32_t sub = 0; sub < max_sub; sub++) {
        uint64_t bit = 1ULL << (sub & 63U);
        if ((sub_fenced_bm[sub >> 6] & bit) == 0 && sub_is_quarantined(sub)) {
            uint32_t sb = sub << 12;
            uint32_t se = sb + (1U << 12);
            if (se > pool_total_pages) se = pool_total_pages;
            if (se > sb) page_bm_clear_range(sb, se - sb);
            sub_fenced_bm[sub >> 6] |= bit;
        }
    }
}

// Materializes a 1 GiB (or final tail) placeholder slice at [slice_off, slice_off + slice_sz).
// Returns:  1 = materialized (possibly with quarantined 256 MiB sub-slices),
//           0 = carved slice failed (quarantine this slice),
//          -1 = failed to split placeholder (quarantine remaining slices).
static int materialize_placeholder_slice(uint8_t *base, size_t total_sz, size_t slice_off, size_t slice_sz) {
    uint8_t *cur = base + slice_off;
    if (slice_off + slice_sz < total_sz) {
        if (!VirtualFree(cur, slice_sz, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            return -1;
        }
    }

    int tried_huge = 0;
    size_t used_large = (size_t)fa_atomic_load_u64(&pool_huge_1g_bytes) +
                        (size_t)fa_atomic_load_u64(&pool_large_2m_bytes);
    if (!pool_huge_1g_failed && slice_sz == (1ULL << 30) && used_large + slice_sz <= pool_large_budget) {
        tried_huge = 1;
        FA_MEM_EXTENDED_PARAMETER ext_huge;
        ext_huge.TypeAndReserved = FA_MEM_EXT_PARAM_ATTR_FLAGS;
        ext_huge.ULong64         = FA_MEM_NONPAGED_HUGE;
        void *v = TEST_FAIL_HUGE ? NULL : pVirtualAlloc2(
            NULL, cur, slice_sz,
            MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
            PAGE_READWRITE, &ext_huge, 1);
        if (v) {
            uint32_t c_start = (uint32_t)(slice_off >> COMMIT_CHUNK_SHIFT);
            uint32_t c_cnt   = (uint32_t)(slice_sz >> COMMIT_CHUNK_SHIFT);
            commit_bm_set_range(c_start, c_cnt);
            fa_atomic_fetch_add_u64(&pool_huge_1g_bytes, slice_sz);
            fa_atomic_fetch_add_u64(&pool_large_bytes, slice_sz);
            fa_atomic_store_i32(&pool_has_large_pages, 1);
            return 1;
        }
        pool_huge_1g_failed = 1;
    }

    if (!pool_large_2m_failed && used_large + slice_sz <= pool_large_budget) {
        tried_huge = 1;
        void *v = TEST_FAIL_HUGE ? NULL : pVirtualAlloc2(
            NULL, cur, slice_sz,
            MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
            PAGE_READWRITE, NULL, 0);
        if (v) {
            uint32_t c_start = (uint32_t)(slice_off >> COMMIT_CHUNK_SHIFT);
            uint32_t c_cnt   = (uint32_t)(slice_sz >> COMMIT_CHUNK_SHIFT);
            commit_bm_set_range(c_start, c_cnt);
            fa_atomic_fetch_add_u64(&pool_large_2m_bytes, slice_sz);
            fa_atomic_fetch_add_u64(&pool_large_bytes, slice_sz);
            fa_atomic_store_i32(&pool_has_large_pages, 1);
            return 1;
        }
        // Fallback: split 1 GiB slice into 4 x 256 MiB sub-placeholders for 2 MiB large pages
        if (slice_sz == (1ULL << 30)) {
            const size_t sub_sz = 256ULL << 20;
            uint32_t first_sub = (uint32_t)(slice_off >> 28);
            uint32_t ok_subs = 0;
            int split_k0_failed = 0;
            for (size_t k = 0; k < 4; k++) {
                size_t sub_off = slice_off + k * sub_sz;
                uint8_t *sub = base + sub_off;
                if (k < 3) {
                    if (!VirtualFree(sub, sub_sz, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                        pool_large_2m_failed = 1;
                        if (k == 0) {
                            split_k0_failed = 1;
                            break;
                        }
                        size_t rem_sz = (4U - k) * sub_sz;
                        void *rv = (TEST_FAIL_RESTORE && tried_huge) ? NULL : pVirtualAlloc2(
                            NULL, sub, rem_sz, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
                        if (rv) {
                            ok_subs += (uint32_t)(4U - k);
                        } else {
                            for (size_t qk = k; qk < 4; qk++) {
                                sub_quarantine_set(first_sub + (uint32_t)qk);
                            }
                        }
                        break;
                    }
                }
                size_t cur_used = (size_t)fa_atomic_load_u64(&pool_huge_1g_bytes) +
                                  (size_t)fa_atomic_load_u64(&pool_large_2m_bytes);
                if (!pool_large_2m_failed && cur_used + sub_sz <= pool_large_budget) {
                    tried_huge = 1;
                    void *sv = TEST_FAIL_HUGE ? NULL : pVirtualAlloc2(
                        NULL, sub, sub_sz,
                        MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, NULL, 0);
                    if (sv) {
                        uint32_t c_start = (uint32_t)(sub_off >> COMMIT_CHUNK_SHIFT);
                        uint32_t c_cnt   = (uint32_t)(sub_sz >> COMMIT_CHUNK_SHIFT);
                        commit_bm_set_range(c_start, c_cnt);
                        fa_atomic_fetch_add_u64(&pool_large_2m_bytes, sub_sz);
                        fa_atomic_fetch_add_u64(&pool_large_bytes, sub_sz);
                        fa_atomic_store_i32(&pool_has_large_pages, 1);
                        ok_subs++;
                        continue;
                    }
                    pool_large_2m_failed = 1;
                }
                void *rv = (TEST_FAIL_RESTORE && tried_huge) ? NULL : pVirtualAlloc2(
                    NULL, sub, sub_sz, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
                if (rv) {
                    ok_subs++;
                } else {
                    sub_quarantine_set(first_sub + (uint32_t)k);
                }
            }
            if (!split_k0_failed) {
                if (ok_subs == 0) {
                    sub_quarantine_clear_4(first_sub);
                    return 0;
                }
                return 1;
            }
        }
        pool_large_2m_failed = 1;
    }

    void *rv = (TEST_FAIL_RESTORE && tried_huge) ? NULL : pVirtualAlloc2(
        NULL, cur, slice_sz,
        MEM_RESERVE | MEM_REPLACE_PLACEHOLDER,
        PAGE_READWRITE, NULL, 0);
    return (rv != NULL) ? 1 : 0;
}

// Must be called with huge_lock held
static void materialize_placeholders_up_to(uint8_t *base, size_t psz, size_t end_byte) {
    while (pool_placeholder_off < end_byte && pool_placeholder_off < psz) {
        size_t slice_off = pool_placeholder_off;
        size_t slice_sz = 1ULL << 30;
        if (slice_off + slice_sz > psz) {
            slice_sz = psz - slice_off;
        }
        uint32_t s = (uint32_t)(slice_off >> 30);
        int rc = materialize_placeholder_slice(base, psz, slice_off, slice_sz);
        if (rc == 1) {
            fa_atomic_store_i32(&slice_state[s], 2);
            pool_placeholder_off += slice_sz;
        } else if (rc == 0) {
            fa_atomic_store_i32(&slice_state[s], 3);
            pool_placeholder_off += slice_sz;
        } else {
            uint32_t max_s = (uint32_t)((psz + (1ULL << 30) - 1ULL) >> 30);
            for (uint32_t qs = s; qs < max_s; qs++) {
                fa_atomic_store_i32(&slice_state[qs], 3);
            }
            pool_placeholder_off = psz;
            break;
        }
    }
}

// Ensures [p .. p + npages - 1] are backed and committed outside pool_lock so other
// threads never stall on pool_lock while the kernel zeroes a 1 GiB / 2 MiB slice.
static int ensure_pages_committed(uint32_t p, uint32_t npages) {
    uint32_t s0   = p >> 14;
    uint32_t s1   = (p + npages - 1U) >> 14;
    uint32_t sub0 = p >> 12;
    uint32_t sub1 = (p + npages - 1U) >> 12;
    uint32_t c_start = p >> COMMIT_PAGES_SHIFT;
    uint32_t c_end   = (p + npages - 1U) >> COMMIT_PAGES_SHIFT;

    int fast_ok = 1;
    for (uint32_t s = s0; s <= s1; s++) {
        int32_t st = fa_atomic_load_i32(&slice_state[s]);
        if (st == 3) return 0;
        if (st != 2) { fast_ok = 0; break; }
    }
    if (fast_ok) {
        for (uint32_t sub = sub0; sub <= sub1; sub++) {
            if (sub_is_quarantined(sub)) return 0;
        }
        for (uint32_t c = c_start; c <= c_end; c++) {
            uint64_t w = fa_atomic_load_u64(&commit_bm[c >> 6]);
            if (FA_UNLIKELY(((w >> (c & 63U)) & 1ULL) == 0)) {
                fast_ok = 0;
                break;
            }
        }
        if (fast_ok) return 1;
    }

    DWORD saved_err = GetLastError();
    if (!fa_lock(&huge_lock)) return 0;
    if (pool_uses_placeholders) {
        size_t psz = (size_t)fa_atomic_load_u64(&pool_size);
        materialize_placeholders_up_to(pool_base, psz, (size_t)(p + npages) << PAGE_SHIFT);
    }
    for (uint32_t s = s0; s <= s1; s++) {
        if (fa_atomic_load_i32(&slice_state[s]) == 3) {
            fa_unlock(&huge_lock);
            SetLastError(saved_err);
            return 0;
        }
    }
    for (uint32_t sub = sub0; sub <= sub1; sub++) {
        if (sub_is_quarantined(sub)) {
            fa_unlock(&huge_lock);
            SetLastError(saved_err);
            return 0;
        }
    }
    size_t psz = (size_t)fa_atomic_load_u64(&pool_size);
    for (uint32_t c = c_start; c <= c_end; c++) {
        uint32_t cw = c >> 6;
        uint64_t cb = 1ULL << (c & 63U);
        uint64_t w = fa_atomic_load_u64(&commit_bm[cw]);
        if (FA_UNLIKELY((w & cb) == 0)) {
            uint8_t *addr = pool_base + ((size_t)c << COMMIT_CHUNK_SHIFT);
            size_t   rem  = psz - ((size_t)c << COMMIT_CHUNK_SHIFT);
            size_t   csz  = (rem < COMMIT_CHUNK_BYTES) ? rem : COMMIT_CHUNK_BYTES;
            if (!VirtualAlloc(addr, csz, MEM_COMMIT, PAGE_READWRITE)) {
                fa_unlock(&huge_lock);
                SetLastError(saved_err);
                return 0;
            }
            fa_atomic_store_u64(&commit_bm[cw], w | cb);
            fa_atomic_fetch_add_u64(&pool_4k_commit_bytes, csz);
        }
    }
    fa_unlock(&huge_lock);
    SetLastError(saved_err);
    return 1;
}

static int32_t pool_alloc_pages(uint32_t npages, int *is_fresh) {
    if (npages == 0 || npages > pool_total_pages) return -1;

retry_alloc:;
    uint32_t alloc_p = 0;
    int fresh = 0;

    if (!fa_lock(&pool_lock)) return -1;

    if (npages == 1U) {
        uint32_t l1_cnt = (pool_total_pages + 4095U) >> 12;
        for (uint32_t g = 0; g < l1_cnt; g++) {
            uint64_t l1 = page_bm_l1[g];
            if (!l1) continue;
            uint32_t w = (g << 6) + fa_ctz64(l1);
            uint32_t b = fa_ctz64(page_bm_l2[w]);
            uint32_t p = (w << 6) + b;
            if (p >= pool_total_pages) break;
            uint32_t prev_hw = pool_high_water;
            page_bm_clear_free(p);
            if (p + 1U > prev_hw) fa_atomic_store_u32(&pool_high_water, p + 1U);
            uint32_t lp = pool_live_pages + 1U;
            fa_atomic_store_u32(&pool_live_pages, lp);
            if (lp > pool_peak_pages) fa_atomic_store_u32(&pool_peak_pages, lp);
            alloc_p = p;
            fresh = (p >= prev_hw);
            fa_unlock(&pool_lock);
            goto got_pages;
        }
        fa_unlock(&pool_lock);
        return -1;
    }

    uint32_t limit = pool_total_pages;
    uint32_t p = 0;
    while (p <= limit - npages) {
        uint32_t g = p >> 12;
        if (page_bm_l1[g] == 0) {
            p = (g + 1U) << 12;
            continue;
        }
        uint32_t w = p >> 6;
        uint64_t word = page_bm_l2[w] >> (p & 63U);
        if (word == 0) {
            p = (w + 1U) << 6;
            continue;
        }
        p += fa_ctz64(word);
        if (p > limit - npages) break;

        uint32_t rem = npages;
        uint32_t cur = p;
        int ok = 1;
        while (rem > 0) {
            uint32_t cw = cur >> 6;
            uint32_t cb = cur & 63U;
            uint32_t need = 64U - cb;
            if (need > rem) need = rem;
            uint64_t shifted = page_bm_l2[cw] >> cb;
            uint64_t mask = (need == 64U) ? ~0ULL : ((1ULL << need) - 1ULL);
            if ((shifted & mask) != mask) {
                uint32_t fail_off = fa_ctz64(~shifted);
                p = cur + fail_off + 1U;
                ok = 0;
                break;
            }
            cur += need;
            rem -= need;
        }
        if (ok) {
            uint32_t prev_hw = pool_high_water;
            page_bm_clear_range(p, npages);
            if (p + npages > prev_hw) fa_atomic_store_u32(&pool_high_water, p + npages);
            uint32_t lp = pool_live_pages + npages;
            fa_atomic_store_u32(&pool_live_pages, lp);
            if (lp > pool_peak_pages) fa_atomic_store_u32(&pool_peak_pages, lp);
            alloc_p = p;
            fresh = (p >= prev_hw);
            fa_unlock(&pool_lock);
            goto got_pages;
        }
    }

    fa_unlock(&pool_lock);
    return -1;

got_pages:
    if (FA_UNLIKELY(!ensure_pages_committed(alloc_p, npages))) {
        uint32_t end = alloc_p + npages;
        int hit_quarantine = 0;
        fa_lock(&pool_lock);
        // Pages of a lost slice stay taken, another thread can have fenced it already
        for (uint32_t q = alloc_p, next; q < end; q = next) {
            next = ((q >> 12) + 1U) << 12;
            if (next > end) next = end;
            if (page_is_quarantined(q)) hit_quarantine = 1;
            else page_bm_set_range(q, next - q);
        }
        fence_quarantined_pages_locked();
        if (pool_live_pages >= npages) fa_atomic_store_u32(&pool_live_pages, pool_live_pages - npages);
        fa_unlock(&pool_lock);
        if (hit_quarantine) goto retry_alloc;
        return -1;
    }
    if (is_fresh) *is_fresh = fresh;
    return (int32_t)alloc_p;
}

static void pool_free_pages(uint32_t start_page, uint32_t npages) {
    if (!fa_lock(&pool_lock)) return;
    for (uint32_t k = 0; k < npages; k++) {
        fa_atomic_store_u8(&page_metas[start_page + k].kind, KIND_FREE);
    }
    page_bm_set_range(start_page, npages);
    if (pool_live_pages >= npages) fa_atomic_store_u32(&pool_live_pages, pool_live_pages - npages);
    fa_unlock(&pool_lock);
}

static void pool_free_large(uint32_t head) {
    if (!fa_lock(&pool_lock)) return;
    PageMeta *pm = &page_metas[head];
    if (FA_UNLIKELY(pm->kind != KIND_LARGE_HEAD)) {
        fa_unlock(&pool_lock);
        abort();
    }
    uint32_t npages = pm->free_count;
    for (uint32_t k = 0; k < npages; k++) {
        fa_atomic_store_u8(&page_metas[head + k].kind, KIND_FREE);
    }
    page_bm_set_range(head, npages);
    if (pool_live_pages >= npages) fa_atomic_store_u32(&pool_live_pages, pool_live_pages - npages);
    fa_unlock(&pool_lock);
}

// Returns the unused tail pages of a large span to the pool, and its new usable size
static size_t pool_shrink_large(uint32_t head, size_t size) {
    PageMeta *pm = &page_metas[head];
    uint32_t keep = (uint32_t)((pm->base_bias + size + PAGE_SIZE_FA - 1ULL) >> PAGE_SHIFT);
    if (keep == 0) keep = 1U;
    if (keep < pm->free_count && fa_lock(&pool_lock)) {
        uint32_t drop = pm->free_count - keep;
        for (uint32_t k = 0; k < drop; k++) {
            fa_atomic_store_u8(&page_metas[head + keep + k].kind, KIND_FREE);
        }
        pm->free_count = keep;
        page_bm_set_range(head + keep, drop);
        if (pool_live_pages >= drop) fa_atomic_store_u32(&pool_live_pages, pool_live_pages - drop);
        fa_unlock(&pool_lock);
    }
    return ((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias;
}

// ============================================================================
// Exact Per-Arena Binary Min-Heap of Partially-Free Slabs
// ============================================================================
FA_INLINE int arena_heap_push(Arena *a, uint32_t pidx) {
    if (a->avail_len >= a->avail_cap) {
        uint32_t old_cap = a->avail_cap;
        uint32_t *old_heap = a->avail_heap;
        uint32_t ncap = (old_cap == 0) ? 16U : (old_cap << 1);
        size_t got_bytes = 0;
        uint32_t *nh = (uint32_t *)meta_alloc((size_t)ncap * sizeof(uint32_t), &got_bytes);
        if (!nh) return 0;
        if (a->avail_len > 0) {
            memcpy(nh, old_heap, (size_t)a->avail_len * sizeof(uint32_t));
        }
        a->avail_heap = nh;
        a->avail_cap = (uint32_t)(got_bytes / sizeof(uint32_t));
        if (old_heap) {
            meta_free(old_heap, (size_t)old_cap * sizeof(uint32_t));
        }
    }
    uint32_t i = a->avail_len++;
    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= pidx) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    a->avail_heap[i] = pidx;
    page_metas[pidx].heap_pos = i;
    return 1;
}

FA_INLINE void arena_heap_remove(Arena *a, uint32_t pidx) {
    uint32_t i = page_metas[pidx].heap_pos;
    if (i >= a->avail_len) return;
    page_metas[pidx].heap_pos = 0xFFFFFFFFU;
    uint32_t last = a->avail_heap[--a->avail_len];
    if (i == a->avail_len) return;

    while (i > 0) {
        uint32_t parent = (i - 1U) >> 1;
        uint32_t pp = a->avail_heap[parent];
        if (pp <= last) break;
        a->avail_heap[i] = pp;
        page_metas[pp].heap_pos = i;
        i = parent;
    }
    for (;;) {
        uint32_t l = (i << 1) + 1U;
        if (l >= a->avail_len) break;
        uint32_t r = l + 1U;
        uint32_t c = (r < a->avail_len && a->avail_heap[r] < a->avail_heap[l]) ? r : l;
        uint32_t cp = a->avail_heap[c];
        if (last <= cp) break;
        a->avail_heap[i] = cp;
        page_metas[cp].heap_pos = i;
        i = c;
    }
    a->avail_heap[i] = last;
    page_metas[last].heap_pos = i;
}

// ============================================================================
// Windows Large-Page Privilege & Unified 128 GiB Virtual Pool Setup
// ============================================================================
// Uses ntdll!RtlAdjustPrivilege with the well-known [MS-LSAD] LUID 4
// (SE_LOCK_MEMORY_PRIVILEGE): avoids advapi32.dll dependency and avoids
// LookupPrivilegeValueA's RPC call to lsass.exe inside DllMain loader lock.
typedef LONG (WINAPI *PFN_RtlAdjustPrivilege)(ULONG, BOOLEAN, BOOLEAN, PBOOLEAN);
#define FA_SE_LOCK_MEMORY_PRIVILEGE 4UL

static int enable_lock_memory_privilege(void) {
    HMODULE hnt = GetModuleHandleA("ntdll.dll");
    if (!hnt) return 0;
    PFN_RtlAdjustPrivilege pRtlAdjustPrivilege =
        (PFN_RtlAdjustPrivilege)(uintptr_t)GetProcAddress(hnt, "RtlAdjustPrivilege");
    if (!pRtlAdjustPrivilege) return 0;
    BOOLEAN was_enabled = FALSE;
    LONG st = pRtlAdjustPrivilege(FA_SE_LOCK_MEMORY_PRIVILEGE, TRUE, FALSE, &was_enabled);
    return (st == 0) ? 1 : 0; // STATUS_SUCCESS == 0
}

static size_t auto_target_large_bytes(void) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return 4ULL << 30;
    size_t avail = (size_t)ms.ullAvailPhys;
    size_t total = (size_t)ms.ullTotalPhys;
    // Leave at least 4 GiB headroom for Windows + GPU + drivers
    size_t budget = (avail > (4ULL << 30)) ? (avail - (4ULL << 30)) : 0ULL;
    size_t cap60  = (total / 10ULL) * 6ULL;
    if (budget > cap60) budget = cap60;
    if (budget > (16ULL << 30)) budget = 16ULL << 30;
    // Round down to 1 GiB boundary
    return budget & ~((1ULL << 30) - 1ULL);
}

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

static void init_arena(uint16_t aid, uint8_t bclass, uint32_t slot_size,
                       uintptr_t pc, uint8_t is_nursery) {
    Arena *a = &arenas[aid];
    a->lock           = 0;
    a->slot_size      = slot_size;
    a->magic_mul      = ((1ULL << 40) + slot_size - 1ULL) / slot_size;
    a->avail_heap     = NULL;
    a->avail_len      = 0;
    a->avail_cap      = 0;
    a->live_pages     = 0;
    a->peak_pages     = 0;
    a->cur_pidx       = 0xFFFFFFFFU;
    a->cur_slot       = 0;
    a->caller_pc      = pc;
    a->color_seq      = (uint16_t)(aid * 17U);
    a->slabs_minted   = 0;
    a->base_class     = bclass;
    a->min_slab_pages = (slot_size <= 1024U) ? 1U : (uint8_t)MED_SLAB_PAGES;
    a->is_nursery     = is_nursery;
    a->no_color       = 0;
}

static void arena_free_direct(uintptr_t off, uint32_t pidx, uint32_t head, PageMeta *pm);

static WtlsCache *wtls_alloc_cache(void) {
    if (!fa_lock(&meta_lock)) return NULL;
    WtlsCache *c = wtls_free_list;
    if (c) {
        wtls_free_list = c->next_free;
        fa_unlock(&meta_lock);
        c->next_free = NULL;
        return c;
    }
    size_t csz = (sizeof(WtlsCache) + 63ULL) & ~63ULL;
    if (meta_lp_pool && meta_lp_bump + csz <= META_LP_BYTES) {
        c = (WtlsCache *)(meta_lp_pool + meta_lp_bump);
        fa_atomic_store_u64(&meta_lp_bump, meta_lp_bump + csz);
        fa_unlock(&meta_lock);
        memset(c, 0, sizeof(WtlsCache));
        return c;
    }
    if (meta_pool && meta_bump + csz <= META_POOL_BYTES) {
        if (meta_bump + csz > meta_committed) {
            size_t need = ((meta_bump + csz) + (2ULL << 20) - 1ULL) & ~((2ULL << 20) - 1ULL);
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
        c = (WtlsCache *)(meta_pool + meta_bump);
        fa_atomic_store_u64(&meta_bump, meta_bump + csz);
        fa_unlock(&meta_lock);
        memset(c, 0, sizeof(WtlsCache));
        return c;
    }
    fa_unlock(&meta_lock);
    DWORD saved_err = GetLastError();
    c = (WtlsCache *)VirtualAlloc(NULL, csz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (c) SetLastError(saved_err);
    return c;
}

static void wtls_return_cache(WtlsCache *c) {
    if (!c || !fa_lock(&meta_lock)) return;
    c->next_free = wtls_free_list;
    wtls_free_list = c;
    fa_unlock(&meta_lock);
}

static void wtls_flush_thread(WtlsCache *c) {
    if (!c || c == WTLS_EXITED) return;
    tls_wtls_ptr = WTLS_EXITED;
    uintptr_t pbase = (uintptr_t)pool_base;
    for (int i = 0; i < WTLS_BUCKETS; i++) {
        uint16_t cnt = c->b[i].count;
        c->b[i].count = 0;
        for (uint16_t j = 0; j < cnt; j++) {
            void *p = c->b[i].ptrs[j];
            uintptr_t off = (uintptr_t)p - pbase;
            uint32_t pidx = (uint32_t)(off >> PAGE_SHIFT);
            uint32_t head = page_metas[pidx].head_page;
            arena_free_direct(off, pidx, head, &page_metas[head]);
        }
    }
    wtls_return_cache(c);
}

static WtlsCache *wtls_get_or_init(void) {
    WtlsCache *c = tls_wtls_ptr;
    if (FA_LIKELY((uintptr_t)c > 1ULL)) return c;
    if (c == WTLS_EXITED) return NULL;
    c = wtls_alloc_cache();
    if (!c) return NULL;
    tls_wtls_ptr = c;
    return c;
}

static uint8_t *alloc_unified_pool(int target_proc, int has_lock_priv, size_t test_pool_bytes, size_t *out_mapped_sz) {
    *out_mapped_sz = 0;
    if (!target_proc) {
        if (test_pool_bytes > 0) {
            uint8_t *p = (uint8_t *)VirtualAlloc(NULL, test_pool_bytes, MEM_RESERVE, PAGE_READWRITE);
            if (p) *out_mapped_sz = test_pool_bytes;
            return p;
        }
        static const size_t try_non_target[] = { 4ULL << 30, 1ULL << 30, 256ULL << 20, 64ULL << 20 };
        for (size_t i = 0; i < sizeof(try_non_target) / sizeof(try_non_target[0]); i++) {
            uint8_t *p = (uint8_t *)VirtualAlloc(NULL, try_non_target[i], MEM_RESERVE, PAGE_READWRITE);
            if (p) {
                *out_mapped_sz = try_non_target[i];
                return p;
            }
        }
        return NULL;
    }

    size_t want_large = 0;
    SIZE_T lp_min = GetLargePageMinimum();

    if (cfg_pool_gb >= 0 && lp_min > 0 && has_lock_priv) {
        if (cfg_pool_gb > 0) {
            want_large = (size_t)cfg_pool_gb << 30;
            if (want_large > ((size_t)MAX_POOL_GB << 30)) want_large = (size_t)MAX_POOL_GB << 30;
        } else {
            want_large = auto_target_large_bytes();
        }
        want_large &= ~(lp_min - 1ULL);
    }

    // Path 1: Contiguous placeholder window (up to 128 GiB, aligned to 1 GiB) fronted by
    //         1 GiB Huge Pages (MEM_EXTENDED_PARAMETER_NONPAGED_HUGE), stepping down
    //         to 2 MiB Large Pages and lazy 4 KiB demand-commit overflow on demand.
    static const uint64_t try_gb[] = { MAX_POOL_GB, 64ULL, 32ULL, 16ULL, 8ULL, 4ULL, 1ULL };
    size_t ntry = test_pool_bytes ? 1 : (sizeof(try_gb) / sizeof(try_gb[0]));

    if (want_large > 0 && pVirtualAlloc2) {
        FA_MEM_ADDRESS_REQUIREMENTS req;
        req.LowestStartingAddress = NULL;
        req.HighestEndingAddress  = NULL;
        req.Alignment             = (lp_min < (1ULL << 30)) ? (1ULL << 30) : lp_min;

        FA_MEM_EXTENDED_PARAMETER ext;
        ext.TypeAndReserved = FA_MEM_EXT_PARAM_ADDR_REQ;
        ext.Pointer         = &req;

        for (size_t i = 0; i < ntry; i++) {
            size_t total_sz = test_pool_bytes ? test_pool_bytes : ((size_t)try_gb[i] << 30);
            uint8_t *base = (uint8_t *)pVirtualAlloc2(
                NULL, NULL, total_sz, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &ext, 1);
            if (!base && req.Alignment > lp_min) {
                req.Alignment = lp_min;
                base = (uint8_t *)pVirtualAlloc2(
                    NULL, NULL, total_sz, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &ext, 1);
            }
            if (base) {
                if (want_large > total_sz) want_large = total_sz & ~(lp_min - 1ULL);
                pool_large_budget      = want_large;
                pool_uses_placeholders = 1;
                pool_placeholder_off   = 0;
                *out_mapped_sz         = total_sz;
                return base;
            }
        }
    }

    // Path 2: Single contiguous VirtualAlloc(MEM_LARGE_PAGES) descending fallback (older Windows)
    if (want_large > 0 && !TEST_FAIL_HUGE) {
        size_t max_lp = test_pool_bytes ? test_pool_bytes : want_large;
        if (want_large < max_lp) max_lp = want_large;
        for (size_t sz = max_lp; sz >= (1ULL << 30); sz -= (512ULL << 20)) {
            sz &= ~(lp_min - 1ULL);
            uint8_t *p = (uint8_t *)VirtualAlloc(
                NULL, sz, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
            if (p) {
                uint32_t committed_chunks = (uint32_t)(sz >> COMMIT_CHUNK_SHIFT);
                commit_bm_set_range(0, committed_chunks);
                fa_atomic_store_u64(&pool_large_bytes, sz);
                fa_atomic_store_u64(&pool_large_2m_bytes, sz);
                fa_atomic_store_i32(&pool_has_large_pages, 1);
                *out_mapped_sz = sz;
                return p;
            }
            if (sz < (1536ULL << 20)) break;
        }
    }

    // Path 3: Pure demand-committed MEM_RESERVE fallback (descending up to 128 GiB)
    for (size_t i = 0; i < ntry; i++) {
        size_t total_sz = test_pool_bytes ? test_pool_bytes : ((size_t)try_gb[i] << 30);
        uint8_t *p = (uint8_t *)VirtualAlloc(NULL, total_sz, MEM_RESERVE, PAGE_READWRITE);
        if (p) {
            *out_mapped_sz = total_sz;
            return p;
        }
    }
    return NULL;
}

static PageMeta *alloc_page_metas(size_t mapped_sz, int has_lock_priv, size_t large_budget) {
    if (mapped_sz == 0) return NULL;
    size_t pm_bytes = (mapped_sz >> PAGE_SHIFT) * sizeof(PageMeta);
    if (pm_bytes < 4096ULL) pm_bytes = 4096ULL;
    SIZE_T lp_min = GetLargePageMinimum();

    if (has_lock_priv && lp_min > 0 && !TEST_FAIL_HUGE) {
        size_t budget_pm = (large_budget >> PAGE_SHIFT) * sizeof(PageMeta);
        size_t lp_front = (budget_pm > (16ULL << 20)) ? budget_pm : (16ULL << 20);
        lp_front = (lp_front + lp_min - 1ULL) & ~(lp_min - 1ULL);
        size_t pm_lp_round = (pm_bytes + lp_min - 1ULL) & ~(lp_min - 1ULL);
        if (lp_front >= pm_lp_round) {
            PageMeta *pm = (PageMeta *)VirtualAlloc(
                NULL, pm_lp_round, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
            if (pm) return pm;
        } else if (pVirtualAlloc2 && pm_bytes > lp_front) {
            size_t tail_bytes = ((pm_bytes - lp_front) + 4095ULL) & ~4095ULL;
            size_t total_pm = lp_front + tail_bytes;
            FA_MEM_ADDRESS_REQUIREMENTS req;
            req.LowestStartingAddress = NULL;
            req.HighestEndingAddress  = NULL;
            req.Alignment             = lp_min;
            FA_MEM_EXTENDED_PARAMETER ext;
            ext.TypeAndReserved = FA_MEM_EXT_PARAM_ADDR_REQ;
            ext.Pointer         = &req;
            uint8_t *base = (uint8_t *)pVirtualAlloc2(
                NULL, NULL, total_pm, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &ext, 1);
            if (base) {
                if (VirtualFree(base, lp_front, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                    void *p1 = pVirtualAlloc2(
                        NULL, base, lp_front,
                        MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, NULL, 0);
                    void *p2 = pVirtualAlloc2(
                        NULL, base + lp_front, tail_bytes,
                        MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER,
                        PAGE_READWRITE, NULL, 0);
                    if (p1 && p2) return (PageMeta *)base;
                    VirtualFree(base, 0, MEM_RELEASE);
                    VirtualFree(base + lp_front, 0, MEM_RELEASE);
                } else {
                    VirtualFree(base, 0, MEM_RELEASE);
                }
            }
        }
    }
    return (PageMeta *)VirtualAlloc(NULL, pm_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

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
                }
            }
        }

        int target_proc  = is_target_process();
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
        cfg_stats        = target_proc ? env_flag("FA_STATS", 0) : 0;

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
        for (uint32_t i = 0; i < 9; i++) {
            fa_atomic_store_u16(&aligned_arena_id[i], 0xFFFFU);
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
            336, 352, 384, 416, 448, 480, 496,
            cfg_color ? 576U : 512U,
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
            int keep_tight = cfg_tight_big && (s == 2128U || s == 4640U);
            if (!keep_tight) {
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
        fa_atomic_store_u16(&next_arena, (uint16_t)num_classes);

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
        if (target_proc && cfg_stats && !cfg_inherit_stats) {
            SetEnvironmentVariableA("FA_STATS", NULL);
        }
    } else {
        while (fa_atomic_load_i32(&init_state) != 2) {
            FA_PAUSE();
        }
    }
}

static void on_exit_stats(int is_process_exit) {
    // Only flush TLS magazine on explicit FreeLibrary; during ExitProcess (lpvReserved != NULL),
    // Windows may have forcefully terminated worker threads mid-lock.
    if (!is_process_exit && (uintptr_t)tls_wtls_ptr > 1ULL) {
        wtls_flush_thread(tls_wtls_ptr);
    }
    if (!cfg_stats) return;

    uint64_t h1g = fa_atomic_load_u64(&pool_huge_1g_bytes);
    uint64_t l2m = fa_atomic_load_u64(&pool_large_2m_bytes);
    uint64_t c4k = fa_atomic_load_u64(&pool_4k_commit_bytes);
    uint64_t psz = fa_atomic_load_u64(&pool_size);
    uint32_t ppeak = fa_atomic_load_u32(&pool_peak_pages);
    uint32_t phw = fa_atomic_load_u32(&pool_high_water);
    uint64_t mlpb = fa_atomic_load_u64(&meta_lp_bump);
    uint64_t mb = fa_atomic_load_u64(&meta_bump);
    uint16_t na = fa_atomic_load_u16(&next_arena);

    char buf[2560];
    int pos = snprintf(buf, sizeof(buf),
        "\n[FA-WIN] 1GiB HugePages: %.2f GiB | 2MiB LargePages: %.2f GiB | 4KiB committed: %.2f GiB / %.1f GiB virtual\n"
        "[FA-WIN] peak-live: %.1f MiB | high-water: %.1f MiB | meta: %.1f MiB | arenas: %u/%u | wrap-misses: %u | "
        "flags: lazy=%d a64=%d odd64=%d pcsh=%d ckb=%d ecol=%d hyst=%d wtls=%d nf=%d\n",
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
        cfg_even_color, cfg_recycle_hyst, cfg_wtls, cfg_next_fit);
    if (pos < 0) pos = 0;
    if (pos >= (int)sizeof(buf)) pos = (int)sizeof(buf) - 1;

    uint16_t top[15];
    int top_n = 0;
    for (uint16_t a = 0; a < na; a++) {
        uint32_t pk_pages = fa_atomic_load_u32(&arenas[a].peak_pages);
        if (pk_pages == 0) continue;
        int ins;
        if (top_n == 15) {
            if (pk_pages <= fa_atomic_load_u32(&arenas[top[14]].peak_pages)) continue;
            ins = 14;
        } else {
            ins = top_n++;
        }
        while (ins > 0 && pk_pages > fa_atomic_load_u32(&arenas[top[ins - 1]].peak_pages)) {
            top[ins] = top[ins - 1];
            ins--;
        }
        top[ins] = a;
    }
    for (int i = 0; i < top_n && pos < (int)sizeof(buf) - 120; i++) {
        Arena *a = &arenas[top[i]];
        double pk_mib   = (double)fa_atomic_load_u32(&a->peak_pages) * 0.0625;
        double live_mib = (double)fa_atomic_load_u32(&a->live_pages) * 0.0625;
        uint64_t rel_pc = (uint64_t)a->caller_pc;
        if (exe_base && rel_pc >= (uint64_t)exe_base && rel_pc < (uint64_t)exe_base + (uint64_t)exe_image_size) {
            rel_pc -= (uint64_t)exe_base;
        }
        int added = snprintf(buf + pos, sizeof(buf) - (size_t)pos,
            "  #%2d slot=%5u B | peak=%6.1f MiB (end=%5.1f MiB) | %s rva=0x%" PRIx64 "\n",
            i + 1, (unsigned)a->slot_size, pk_mib, live_mib,
            a->is_nursery ? "nursery" : "dedic  ", rel_pc);
        if (added <= 0) break;
        if (pos + added >= (int)sizeof(buf)) {
            pos = (int)sizeof(buf) - 1;
            break;
        }
        pos += added;
    }
    if (pos > 0) write_stderr_raw(buf, (size_t)pos);
}

// ============================================================================
// Call-Site Lookup & Automatic Promotion
// ============================================================================
FA_INLINE uint16_t lookup_or_promote_arena(int bclass, uintptr_t caller) {
    if (cfg_promote <= 0 || !pc_table) return nursery_arena[bclass];

    uintptr_t bucket_pc = cfg_pc_shift ? (caller >> cfg_pc_shift) : caller;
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
            if (h >= thresh && next_arena < MAX_ARENAS) {
                uint16_t aid = next_arena;
                init_arena(aid, (uint8_t)bclass, class_slots[bclass], caller, 0);
                fa_atomic_store_u16(&next_arena, (uint16_t)(aid + 1U));
                fa_atomic_store_u16(&pc_table[idx].arena_id, aid);
                fa_unlock(&pc_lock);
                tls_pc_cache[tidx].key = key;
                tls_pc_cache[tidx].arena_id = aid;
                return aid;
            }
            if (next_arena >= MAX_ARENAS) {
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

static uint16_t get_or_init_aligned_arena(uint32_t ai) {
    uint16_t aid = fa_atomic_load_u16(&aligned_arena_id[ai]);
    if (FA_LIKELY(aid != 0xFFFFU)) return aid;

    if (!fa_lock(&pc_lock)) return 0xFFFFU;
    aid = aligned_arena_id[ai];
    if (aid == 0xFFFFU && next_arena < MAX_ARENAS) {
        aid = next_arena;
        init_arena(aid, 0xFF, 128U << ai, 0, 1);
        arenas[aid].min_slab_pages = 1U;
        arenas[aid].no_color = 1U;
        fa_atomic_store_u16(&next_arena, (uint16_t)(aid + 1U));
        fa_atomic_store_u16(&aligned_arena_id[ai], aid);
    }
    fa_unlock(&pc_lock);
    return aid;
}

// ============================================================================
// OS Fallback, Large Multi-Page Span, and Arena Slab Allocators
// ============================================================================
static int os_table_ensure_cap(void) {
    if (os_table && (os_used + 1U) * 2U <= os_cap) return 1;
    uint32_t ncap;
    if (!os_table) {
        ncap = OS_INIT_CAP;
    } else if (os_count * 4U < os_cap) {
        ncap = os_cap; // purge tombstones without doubling
    } else {
        ncap = os_cap << 1;
        if (ncap <= os_cap) return 0;
    }
    size_t nbytes = (size_t)ncap * sizeof(OsAllocEntry);
    OsAllocEntry *nt = (OsAllocEntry *)VirtualAlloc(NULL, nbytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!nt) return 0;

    OsAllocEntry *old = os_table;
    if (old) {
        for (uint32_t i = 0; i < os_cap; i++) {
            void *up = old[i].user_ptr;
            if (up && up != OS_TOMBSTONE) {
                uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & (ncap - 1U));
                for (uint32_t j = 0; j < ncap; j++) {
                    uint32_t idx = (start + j) & (ncap - 1U);
                    if (!nt[idx].user_ptr) {
                        nt[idx] = old[i];
                        break;
                    }
                }
            }
        }
    }
    os_table = nt;
    os_cap   = ncap;
    os_used  = os_count;
    if (old) VirtualFree(old, 0, MEM_RELEASE);
    return 1;
}

// Called under os_lock
static OsAllocEntry *os_table_find(const void *up) {
    if (!os_table || os_count == 0) return NULL;
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & mask);
    for (uint32_t i = 0; i < os_cap; i++) {
        OsAllocEntry *e = &os_table[(start + i) & mask];
        if (!e->user_ptr) return NULL;
        if (e->user_ptr == up) return e;
    }
    return NULL;
}

static void os_filter_inc(uintptr_t addr) {
    uint32_t idx = (uint32_t)(hash64((uint64_t)addr) & 1023U);
    fa_atomic_store_u32(&os_filter[idx], fa_atomic_load_u32(&os_filter[idx]) + 1U);
}

static void os_filter_dec(uintptr_t addr) {
    uint32_t idx = (uint32_t)(hash64((uint64_t)addr) & 1023U);
    uint32_t cur = fa_atomic_load_u32(&os_filter[idx]);
    if (cur > 0U) fa_atomic_store_u32(&os_filter[idx], cur - 1U);
}

static uint32_t os_table_insert_locked(void *raw, void *up, size_t usable, OsSlab *slab) {
    if (!os_table_ensure_cap()) return UINT32_MAX;
    uint32_t mask = os_cap - 1U;
    uint32_t start = (uint32_t)(hash64((uint64_t)(uintptr_t)up) & mask);
    uint32_t first_tomb = UINT32_MAX;
    uint32_t dst = UINT32_MAX;
    for (uint32_t i = 0; i < os_cap; i++) {
        uint32_t idx = (start + i) & mask;
        void *cur = os_table[idx].user_ptr;
        if (!cur) {
            dst = (first_tomb != UINT32_MAX) ? first_tomb : idx;
            break;
        }
        if (cur == OS_TOMBSTONE && first_tomb == UINT32_MAX) {
            first_tomb = idx;
        }
    }
    if (dst == UINT32_MAX) dst = first_tomb;
    if (dst == UINT32_MAX) return UINT32_MAX;
    if (os_table[dst].user_ptr == NULL) os_used++;
    os_table[dst].base     = raw;
    os_table[dst].user_ptr = up;
    os_table[dst].usable   = usable;
    os_table[dst].slab     = slab;
    fa_atomic_store_u32(&os_count, os_count + 1U);
    os_filter_inc((uintptr_t)up);
    return dst;
}

static void *os_fallback_alloc(size_t size, size_t align, int zero) {
    if (align < 4096ULL) align = 4096ULL;
    if (FA_UNLIKELY(size > (1ULL << 46) || align > (1ULL << 30))) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    DWORD saved_err = GetLastError();
    void *raw = NULL;
    size_t total = 0;
    if (align <= PAGE_SIZE_FA) {
        size_t direct_sz = (size + 4095ULL) & ~4095ULL;
        if (direct_sz == 0) direct_sz = 4096ULL;
        raw = VirtualAlloc(NULL, direct_sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (raw && (((uintptr_t)raw & (align - 1ULL)) == 0)) {
            total = direct_sz;
        } else if (raw) {
            VirtualFree(raw, 0, MEM_RELEASE);
            raw = NULL;
        }
    }
    if (!raw) {
        total = size + align;
        raw = VirtualAlloc(NULL, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    if (!raw) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    uintptr_t up = ((uintptr_t)raw + align - 1ULL) & ~(align - 1ULL);
    size_t usable = total - (up - (uintptr_t)raw);

    uint32_t dst = UINT32_MAX;
    if (fa_lock(&os_lock)) {
        dst = os_table_insert_locked(raw, (void *)up, usable, NULL);
        fa_unlock(&os_lock);
    }
    if (dst == UINT32_MAX) {
        VirtualFree(raw, 0, MEM_RELEASE);
        fa_set_errno(ENOMEM);
        return NULL;
    }
    SetLastError(saved_err);
    (void)zero; // fresh VirtualAlloc is guaranteed zero-filled by Windows
    return (void *)up;
}

FA_INLINE void os_slab_unlink(OsSlab *s) {
    OsSlab **head = &os_partial_bins[s->bin_idx];
    if (s->prev) s->prev->next = s->next;
    else *head = s->next;
    if (s->next) s->next->prev = s->prev;
    s->prev = NULL;
    s->next = NULL;
}

FA_INLINE void os_slab_link(OsSlab *s) {
    OsSlab **head = &os_partial_bins[s->bin_idx];
    s->prev = NULL;
    s->next = *head;
    if (*head) (*head)->prev = s;
    *head = s;
}

static void *os_arena_fallback_alloc(const Arena *a, size_t req_size, int zero) {
    uint32_t ssz = a->slot_size;
    size_t fb_align = (size_t)ssz & (0ULL - (size_t)ssz);
    if (fb_align < 16ULL) fb_align = 16ULL;

    uint16_t bin_idx;
    if (a->base_class != 0xFF && a->base_class < MAX_CLASSES) {
        bin_idx = a->base_class;
    } else {
        uint32_t ai = 0;
        while (ai < 8U && (128U << ai) < ssz) ai++;
        bin_idx = (uint16_t)(MAX_CLASSES + ai);
    }

    DWORD saved_err = GetLastError();
    if (!fa_lock(&os_lock)) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    OsSlab *s = os_partial_bins[bin_idx];
    if (s) {
        uint32_t nw = ((uint32_t)s->num_slots + 63U) >> 6;
        uint32_t w = s->hint_word;
        while (w < nw && s->bm[w] == 0) w++;
        if (w < nw) {
            uint64_t bits = s->bm[w];
            uint32_t b = fa_ctz64(bits);
            s->bm[w] = bits & (bits - 1ULL);
            s->hint_word = (uint16_t)(s->bm[w] ? w : (w + 1U));
            if (--s->free_count == 0) {
                os_slab_unlink(s);
            }
            uint32_t slot = (w << 6) + b;
            void *p = s->base + (size_t)slot * ssz;
            fa_unlock(&os_lock);
            if (zero) memset(p, 0, ssz);
            else if (req_size < ssz) memset((uint8_t *)p + req_size, 0, ssz - req_size);
            SetLastError(saved_err);
            return p;
        }
    }
    fa_unlock(&os_lock);

    // Allocate 64 KiB OS slab and metadata outside os_lock (respects meta_lock -> os_lock order)
    uint8_t *raw = (uint8_t *)VirtualAlloc(NULL, PAGE_SIZE_FA, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!raw || (((uintptr_t)raw & (PAGE_SIZE_FA - 1ULL)) != 0)) {
        if (raw) VirtualFree(raw, 0, MEM_RELEASE);
        return os_fallback_alloc(req_size, fb_align, zero);
    }
    s = (OsSlab *)meta_alloc(sizeof(OsSlab), NULL);
    if (!s) {
        VirtualFree(raw, 0, MEM_RELEASE);
        return os_fallback_alloc(req_size, fb_align, zero);
    }
    uint16_t nslots = (uint16_t)(PAGE_SIZE_FA / ssz);
    if (nslots == 0) nslots = 1;
    uint32_t full_w = nslots >> 6;
    uint32_t rem_b  = nslots & 63U;
    uint32_t nwords = full_w + (rem_b ? 1U : 0U);
    s->base       = raw;
    s->prev       = NULL;
    s->next       = NULL;
    s->slot_size  = ssz;
    s->num_slots  = nslots;
    s->free_count = (uint16_t)(nslots - 1U);
    s->hint_word  = 0;
    s->bin_idx    = bin_idx;
    for (uint32_t i = 0; i < nwords; i++) s->bm[i] = ~0ULL;
    if (rem_b) s->bm[full_w] = (1ULL << rem_b) - 1ULL;
    s->bm[0] &= ~1ULL; // claim slot 0
    if (s->bm[0] == 0) s->hint_word = 1;

    fa_lock(&os_lock);
    uint32_t dst = os_table_insert_locked(raw, raw, ssz, s);
    if (dst == UINT32_MAX) {
        fa_unlock(&os_lock);
        VirtualFree(raw, 0, MEM_RELEASE);
        meta_free(s, sizeof(OsSlab));
        fa_set_errno(ENOMEM);
        return NULL;
    }
    fa_atomic_store_u32(&os_slab_count, os_slab_count + 1U);
    if (s->free_count > 0) {
        os_slab_link(s);
    }
    fa_unlock(&os_lock);
    SetLastError(saved_err);
    return raw; // fresh VirtualAlloc is already zero-filled
}

static int os_fallback_free(void *p) {
    if (FA_UNLIKELY(p == OS_TOMBSTONE)) return 0;
    // 1-cycle lock-free fast path for non-pool Windows HeapFree / CRT free pointers
    if (FA_LIKELY(fa_atomic_load_u32(&os_count) == 0)) return 0;

    uintptr_t base64k = (uintptr_t)p & ~(PAGE_SIZE_FA - 1ULL);
    int may_direct = (((uintptr_t)p & 4095ULL) == 0) &&
                     (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)(uintptr_t)p) & 1023U)]) != 0);
    int may_slab = (fa_atomic_load_u32(&os_slab_count) != 0) &&
                   (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)base64k) & 1023U)]) != 0);
    if (FA_LIKELY(!may_direct && !may_slab)) return 0;

    if (!fa_lock(&os_lock)) return 1;
    OsAllocEntry *e = may_slab ? os_table_find((void *)base64k) : NULL;
    if (e && e->slab) {
        OsSlab *s = e->slab;
        uintptr_t coff = (uintptr_t)p - base64k;
        uint32_t slot = (uint32_t)(coff / s->slot_size);
        if (FA_UNLIKELY(slot >= s->num_slots || (size_t)slot * s->slot_size != coff)) {
            fa_unlock(&os_lock);
            abort();
        }
        uint32_t w = slot >> 6;
        uint32_t b = slot & 63U;
        uint64_t bit = 1ULL << b;
        if (FA_UNLIKELY((s->bm[w] & bit) != 0)) {
            fa_unlock(&os_lock);
            abort();
        }
        s->bm[w] |= bit;
        if (w < s->hint_word) s->hint_word = (uint16_t)w;
        uint16_t fc = ++s->free_count;
        if (fc == 1U && s->num_slots > 1U) {
            os_slab_link(s);
        }
        if (fc == s->num_slots) {
            if (s->num_slots > 1U) os_slab_unlink(s);
            void *raw = e->base;
            e->user_ptr = OS_TOMBSTONE;
            e->base     = NULL;
            e->slab     = NULL;
            fa_atomic_store_u32(&os_count, os_count - 1U);
            fa_atomic_store_u32(&os_slab_count, os_slab_count - 1U);
            os_filter_dec(base64k);
            fa_unlock(&os_lock);
            DWORD saved_err = GetLastError();
            VirtualFree(raw, 0, MEM_RELEASE);
            SetLastError(saved_err);
            meta_free(s, sizeof(OsSlab));
            return 1;
        }
        fa_unlock(&os_lock);
        return 1;
    }
    e = may_direct ? os_table_find(p) : NULL;
    if (e && !e->slab) {
        void *base = e->base;
        e->user_ptr = OS_TOMBSTONE;
        e->base     = NULL;
        fa_atomic_store_u32(&os_count, os_count - 1U);
        os_filter_dec((uintptr_t)p);
        fa_unlock(&os_lock);
        DWORD saved_err = GetLastError();
        VirtualFree(base, 0, MEM_RELEASE);
        SetLastError(saved_err);
        return 1;
    }
    fa_unlock(&os_lock);
    return 0;
}

static size_t os_fallback_usable(void *p, int *found) {
    if (FA_UNLIKELY(p == OS_TOMBSTONE)) {
        if (found) *found = 0;
        return 0;
    }
    if (FA_LIKELY(fa_atomic_load_u32(&os_count) == 0)) {
        if (found) *found = 0;
        return 0;
    }
    uintptr_t base64k = (uintptr_t)p & ~(PAGE_SIZE_FA - 1ULL);
    int may_direct = (((uintptr_t)p & 4095ULL) == 0) &&
                     (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)(uintptr_t)p) & 1023U)]) != 0);
    int may_slab = (fa_atomic_load_u32(&os_slab_count) != 0) &&
                   (fa_atomic_load_u32(&os_filter[(uint32_t)(hash64((uint64_t)base64k) & 1023U)]) != 0);
    if (FA_LIKELY(!may_direct && !may_slab)) {
        if (found) *found = 0;
        return 0;
    }

    // The table no longer changes when the owner of the lock is gone
    int locked = fa_lock(&os_lock);
    size_t u = 0;
    int hit = 0;
    OsAllocEntry *e = may_slab ? os_table_find((void *)base64k) : NULL;
    if (e && e->slab) {
        OsSlab *s = e->slab;
        uintptr_t coff = (uintptr_t)p - base64k;
        uint32_t slot = (uint32_t)(coff / s->slot_size);
        if (slot < s->num_slots && (size_t)slot * s->slot_size == coff &&
            (s->bm[slot >> 6] & (1ULL << (slot & 63U))) == 0) {
            u = s->slot_size;
        }
        hit = 1;
    } else {
        e = may_direct ? os_table_find(p) : NULL;
        if (e && !e->slab) {
            u = e->usable;
            hit = 1;
        }
    }
    if (locked) fa_unlock(&os_lock);
    if (found) *found = hit;
    return u;
}

// Returns the unused tail pages of a fallback block to Windows, and its new usable size
static size_t os_fallback_shrink(void *p, size_t size, size_t cap) {
    size_t keep = (size + 4095ULL) & ~4095ULL;
    if (keep == 0) keep = 4096ULL;
    if (keep >= cap || !fa_lock(&os_lock)) return cap;
    OsAllocEntry *e = os_table_find(p);
    if (e && !e->slab) {
        DWORD saved_err = GetLastError();
        if (VirtualFree((uint8_t *)p + keep, cap - keep, MEM_DECOMMIT)) {
            e->usable = keep;
            cap = keep;
        }
        SetLastError(saved_err);
    }
    fa_unlock(&os_lock);
    return cap;
}

static void *large_span_alloc(size_t size, size_t align, int zero) {
    if (FA_UNLIKELY(size > (1ULL << 46))) {
        fa_set_errno(ENOMEM);
        return NULL;
    }
    if (align > PAGE_SIZE_FA) {
        return os_fallback_alloc(size, align, zero);
    }
    size_t aligned_req = (size + 63ULL) & ~63ULL;
    if (aligned_req == 0) aligned_req = 64ULL;
    size_t npages_sz = (aligned_req + PAGE_SIZE_FA - 1ULL) >> PAGE_SHIFT;
    if (npages_sz == 0) npages_sz = 1ULL;
    if (npages_sz > (size_t)pool_total_pages) {
        return os_fallback_alloc(size, align, zero);
    }
    uint32_t npages = (uint32_t)npages_sz;

    int is_fresh = 0;
    int32_t start = pool_alloc_pages(npages, &is_fresh);
    if (FA_UNLIKELY(start < 0)) {
        return os_fallback_alloc(size, align, zero);
    }

    size_t span_bytes = (size_t)npages << PAGE_SHIFT;
    size_t slack = span_bytes - aligned_req;
    uint16_t bias = 0;
    if (cfg_slack_col && align <= 64ULL && slack >= 64ULL) {
        uint32_t max_lines = (uint32_t)(slack >> 6);
        if (max_lines > 255U) max_lines = 255U;
        uint32_t seq = fa_atomic_fetch_add_u32(&large_color_seq, 1U);
        bias = (uint16_t)(((seq * 37U) % (max_lines + 1U)) << 6);
    }

    PageMeta *pm = &page_metas[start];
    pm->head_page    = (uint32_t)start;
    pm->free_count   = npages;
    pm->base_bias    = bias;
    for (uint32_t k = 1; k < npages; k++) {
        page_metas[start + (int32_t)k].head_page = (uint32_t)start;
        fa_atomic_store_u8(&page_metas[start + (int32_t)k].kind, KIND_LARGE_TAIL);
    }
    fa_atomic_store_u8(&pm->kind, KIND_LARGE_HEAD);

    void *p = pool_base + ((size_t)(uint32_t)start << PAGE_SHIFT) + bias;
    size_t usable = span_bytes - bias;
    // Invariant Z: keep slack zeroed on recycled spans so HeapSize / _recalloc_base invariants hold
    if (!is_fresh) {
        if (zero) memset(p, 0, usable);
        else if (size < usable) memset((uint8_t *)p + size, 0, usable - size);
    }
    return p;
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

        PageMeta *pm = &page_metas[pidx];
        uint64_t bm_cap = pm->bm ? pm->bm[-1] : 0ULL;
        if (!pm->bm || bm_cap < nwords) {
            uint64_t *old_raw = pm->bm ? (pm->bm - 1) : NULL;
            size_t got_bytes = 0;
            uint64_t *raw = (uint64_t *)meta_alloc((size_t)(nwords + 1U) * sizeof(uint64_t), &got_bytes);
            if (FA_UNLIKELY(!raw)) {
                pool_free_pages(pidx, spages);
                return os_arena_fallback_alloc(a, req_size, zero);
            }
            raw[0] = (got_bytes / sizeof(uint64_t)) - 1ULL;
            pm->bm = raw + 1;
            if (old_raw) {
                meta_free(old_raw, (size_t)(bm_cap + 1ULL) * sizeof(uint64_t));
            }
        }
        for (uint32_t i = 0; i < full_w; i++) pm->bm[i] = ~0ULL;
        if (rem_b) pm->bm[full_w] = (1ULL << rem_b) - 1ULL;

        fa_lock(&a->lock);
        if (FA_UNLIKELY(a->avail_len > 0)) {
            fa_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            fa_lock(&a->lock);
            continue;
        }

        uint16_t bias = 0;
        if (!no_col && cfg_slack_col && tail_slack >= 64ULL) {
            uint32_t max_lines = (uint32_t)(tail_slack >> 6);
            if (max_lines > 1023U) max_lines = 1023U;
            uint32_t seq = a->color_seq++;
            bias = (uint16_t)(((seq * 29U) % (max_lines + 1U)) << 6);
        }

        pm->head_page  = pidx;
        pm->num_slots  = nslots;
        pm->free_count = nslots;
        pm->heap_pos   = 0xFFFFFFFFU;
        pm->base_bias  = bias;
        pm->hint_word  = 0;
        pm->arena_id   = aid;
        pm->slab_pages = (uint8_t)spages;

        if (FA_UNLIKELY(!arena_heap_push(a, pidx))) {
            fa_unlock(&a->lock);
            pool_free_pages(pidx, spages);
            return os_arena_fallback_alloc(a, req_size, zero);
        }

        for (uint32_t k = 1; k < spages; k++) {
            page_metas[pidx + k].head_page = pidx;
            fa_atomic_store_u8(&page_metas[pidx + k].kind, KIND_SLAB_TAIL);
        }
        fa_atomic_store_u8(&pm->kind, KIND_SLAB_HEAD);

        if (a->slabs_minted < 5U) a->slabs_minted++;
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
        if (req < 128ULL) req = 128ULL;
        uint32_t lg = 64U - fa_clz64(req - 1ULL);
        uint32_t ai = (lg <= 7U) ? 0U : (lg - 7U);
        if (ai <= 8U) {
            uint16_t aid = get_or_init_aligned_arena(ai);
            if (aid != 0xFFFFU) {
                return arena_alloc(aid, size, zero);
            }
        }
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
    int pushed = 1;
    // A full slab is not in the heap. When the push fails the next free tries it again.
    if (pm->heap_pos == 0xFFFFFFFFU) {
        pushed = arena_heap_push(a, head);
    }
    // An empty slab restarts at slot 0, and a recycled one must not stay the cursor
    if (fc == pm->num_slots && a->cur_pidx == head) a->cur_pidx = 0xFFFFFFFFU;
    int can_recycle_last = cfg_full_recycle && !a->is_nursery && pm->num_slots >= 32U &&
                           (!cfg_recycle_hyst || a->peak_pages > a->min_slab_pages);
    if (fc == pm->num_slots && (a->avail_len > 1U || can_recycle_last || !pushed)) {
        arena_heap_remove(a, head);
        uint32_t lp = a->live_pages - spages;
        fa_atomic_store_u32(&a->live_pages, lp);
        if (lp == 0) a->slabs_minted = 0;
        for (uint32_t k = 0; k < spages; k++) {
            fa_atomic_store_u8(&page_metas[head + k].kind, KIND_FREE);
        }
        recycle = 1;
    } else if (!pushed && a->cur_pidx == 0xFFFFFFFFU) {
        a->cur_pidx = head;
    }
    fa_unlock(&a->lock);

    if (recycle) {
        pool_free_pages(head, spages);
    }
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
            if (FA_UNLIKELY(cfg_wtls && !tls_is_main)) {
                if (FA_UNLIKELY(fa_atomic_load_u8(&pm->kind) != KIND_SLAB_HEAD)) {
                    abort();
                }
                uint16_t aid = fa_atomic_load_u16(&pm->arena_id);
                if (FA_UNLIKELY(aid >= MAX_ARENAS)) abort();
                uint32_t ssz = arenas[aid].slot_size;
                if (ssz <= 8256U) {
                    WtlsCache *wc = wtls_get_or_init();
                    if (FA_LIKELY(wc != NULL)) {
                        uintptr_t slab_data_off = ((uintptr_t)head << PAGE_SHIFT) + pm->base_bias;
                        if (FA_UNLIKELY(off < slab_data_off)) {
                            abort();
                        }
                        uintptr_t coff = off - slab_data_off;
                        uint32_t slot = (uint32_t)(((uint64_t)coff * arenas[aid].magic_mul) >> 40);
                        if (FA_UNLIKELY(slot >= pm->num_slots || (size_t)slot * ssz != coff)) {
                            abort();
                        }
                        uint64_t *bm = (uint64_t *)(uintptr_t)fa_atomic_load_u64((volatile uint64_t *)&pm->bm);
                        if (FA_UNLIKELY(!bm || (fa_atomic_load_u64(&bm[slot >> 6]) & (1ULL << (slot & 63U))) != 0)) {
                            abort();
                        }
                        WtlsBucket *bk = &wc->b[aid & (WTLS_BUCKETS - 1)];
                        if (bk->count == 0) {
                            bk->arena_id = aid;
                            bk->ptrs[0]  = p;
                            bk->count    = 1;
                            return 1;
                        }
                        if (bk->arena_id == aid) {
                            for (uint16_t j = 0; j < bk->count; j++) {
                                if (FA_UNLIKELY(bk->ptrs[j] == p)) abort();
                            }
                            if (bk->count < WTLS_DEPTH) {
                                bk->ptrs[bk->count++] = p;
                                return 1;
                            }
                        }
                    }
                }
            }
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
            if (pm->bm && (fa_atomic_load_u64(&pm->bm[slot >> 6]) & (1ULL << (slot & 63U))) != 0) {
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

FA_HOOK_FN
static void *__cdecl hook_aligned_malloc(size_t size, size_t align) {
    return dispatch_aligned_alloc(align, size, 0, FA_RESOLVE_CALLER(0));
}

FA_NOINLINE
static void *crt_aligned_realloc_impl(void *p, size_t size, size_t align, uintptr_t caller) {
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
    if (size == 0) {
        if (orig_aligned_free) orig_aligned_free(p);
        return NULL;
    }
    return orig_aligned_realloc ? orig_aligned_realloc(p, size, align) : NULL;
}

FA_HOOK_FN
static void *__cdecl hook_aligned_realloc(void *p, size_t size, size_t align) {
    return crt_aligned_realloc_impl(p, size, align, FA_RESOLVE_CALLER(0));
}

FA_NOINLINE
static void *crt_aligned_recalloc_impl(void *p, size_t n, size_t size, size_t align, uintptr_t caller) {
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
    if (total == 0) {
        if (orig_aligned_free) orig_aligned_free(p);
        return NULL;
    }
    return orig_aligned_recalloc ? orig_aligned_recalloc(p, n, size, align) : NULL;
}

FA_HOOK_FN
static void *__cdecl hook_aligned_recalloc(void *p, size_t n, size_t size, size_t align) {
    return crt_aligned_recalloc_impl(p, n, size, align, FA_RESOLVE_CALLER(0));
}

static void __cdecl hook_aligned_free(void *p) {
    if (!p) return;
    if (try_dispatch_free(p)) return;
    if (orig_aligned_free) orig_aligned_free(p);
}

static size_t __cdecl hook_aligned_msize(void *p, size_t align, size_t offset) {
    (void)align; (void)offset;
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
    return orig_aligned_msize ? orig_aligned_msize(p, align, offset) : (size_t)-1;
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

FA_NOINLINE
static void *cpp_new_aligned_impl(size_t size, size_t align, uintptr_t caller) {
    int saved_local = 0, saved_ucrt = 0, has_ucrt = 0;
    fa_save_errno(&saved_local, &saved_ucrt, &has_ucrt);
    void *p = dispatch_aligned_alloc(align, size, 0, caller);
    if (FA_LIKELY(p != NULL)) {
        fa_restore_errno(saved_local, saved_ucrt, has_ucrt);
        return p;
    }
    if (orig_new_aligned) return orig_new_aligned(size, align);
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

FA_HOOK_FN
static void *__cdecl hook_new_aligned(size_t size, size_t align) {
    return cpp_new_aligned_impl(size, align, FA_RESOLVE_CALLER(0));
}

FA_HOOK_FN
static void *__cdecl hook_new_aligned_nothrow(size_t size, size_t align, const void *nt) {
    (void)nt;
    return dispatch_aligned_alloc(align, size, 0, FA_RESOLVE_CALLER(0));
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

static void __cdecl hook_delete_aligned(void *p, size_t align) {
    if (!p) return;
    if (try_dispatch_free(p)) return;
    if (orig_delete_aligned) orig_delete_aligned(p, align);
    else if (orig_aligned_free) orig_aligned_free(p);
}

static void __cdecl hook_delete_sized_aligned(void *p, size_t s, size_t align) {
    if (!p) return;
    if (try_dispatch_free(p)) return;
    if (orig_delete_sized_aligned) orig_delete_sized_aligned(p, s, align);
    else if (orig_delete_aligned) orig_delete_aligned(p, align);
    else if (orig_aligned_free) orig_aligned_free(p);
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

static void hook_module_iat(HMODULE mod) {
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
            if (is_crt_dll) {
                if (strcmp(fn, "malloc") == 0 || strcmp(fn, "_malloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_malloc, (void **)&orig_malloc);
                } else if (strcmp(fn, "??2@YAPEAX_K@Z") == 0 || strcmp(fn, "??_U@YAPEAX_K@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_new, (void **)&orig_new);
                } else if (strcmp(fn, "??2@YAPEAX_KAEBUnothrow_t@std@@@Z") == 0 ||
                           strcmp(fn, "??_U@YAPEAX_KAEBUnothrow_t@std@@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_new_nothrow, NULL);
                } else if (strcmp(fn, "??2@YAPEAX_KW4align_val_t@std@@@Z") == 0 ||
                           strcmp(fn, "??_U@YAPEAX_KW4align_val_t@std@@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_new_aligned, (void **)&orig_new_aligned);
                } else if (strcmp(fn, "??2@YAPEAX_KW4align_val_t@std@@AEBUnothrow_t@2@@Z") == 0 ||
                           strcmp(fn, "??_U@YAPEAX_KW4align_val_t@std@@AEBUnothrow_t@2@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_new_aligned_nothrow, NULL);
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
                } else if (strcmp(fn, "??3@YAXPEAXW4align_val_t@std@@@Z") == 0 ||
                           strcmp(fn, "??_V@YAXPEAXW4align_val_t@std@@@Z") == 0 ||
                           strcmp(fn, "??3@YAXPEAXW4align_val_t@std@@AEBUnothrow_t@1@@Z") == 0 ||
                           strcmp(fn, "??_V@YAXPEAXW4align_val_t@std@@AEBUnothrow_t@1@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_delete_aligned, (void **)&orig_delete_aligned);
                } else if (strcmp(fn, "??3@YAXPEAX_KW4align_val_t@std@@@Z") == 0 ||
                           strcmp(fn, "??_V@YAXPEAX_KW4align_val_t@std@@@Z") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_delete_sized_aligned, (void **)&orig_delete_sized_aligned);
                } else if (strcmp(fn, "_msize") == 0 || strcmp(fn, "_msize_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_msize, (void **)&orig_msize);
                } else if (strcmp(fn, "_recalloc") == 0 || strcmp(fn, "_recalloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_recalloc, (void **)&orig_recalloc);
                } else if (strcmp(fn, "_expand") == 0 || strcmp(fn, "_expand_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_expand, (void **)&orig_expand);
                } else if (strcmp(fn, "_aligned_malloc") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_aligned_malloc, (void **)&orig_aligned_malloc);
                } else if (strcmp(fn, "_aligned_realloc") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_aligned_realloc, (void **)&orig_aligned_realloc);
                } else if (strcmp(fn, "_aligned_recalloc") == 0 || strcmp(fn, "_aligned_recalloc_base") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_aligned_recalloc, (void **)&orig_aligned_recalloc);
                } else if (strcmp(fn, "_aligned_free") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_aligned_free, (void **)&orig_aligned_free);
                } else if (strcmp(fn, "_aligned_msize") == 0) {
                    patch_iat_entry(slot, (void *)(uintptr_t)hook_aligned_msize, (void **)&orig_aligned_msize);
                }
            }
        }
    }
}

static void install_process_hooks(void) {
    hook_module_iat(GetModuleHandleA(NULL));
    static const char *const crt_mods[] = {
        "ucrtbase.dll", "ucrtbased.dll", "msvcrt.dll",
        "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll"
    };
    for (size_t i = 0; i < sizeof(crt_mods) / sizeof(crt_mods[0]); i++) {
        HMODULE hm = GetModuleHandleA(crt_mods[i]);
        if (hm) hook_module_iat(hm);
    }
}

// Public API exports for standalone DLL injection / custom harnesses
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
    return crt_aligned_realloc_impl(p, s, align, FA_RESOLVE_CALLER(0));
}
FA_EXPORT FA_HOOK_FN void *__cdecl fa_aligned_recalloc(void *p, size_t n, size_t s, size_t align) {
    return crt_aligned_recalloc_impl(p, n, s, align, FA_RESOLVE_CALLER(0));
}
FA_EXPORT void   __cdecl fa_aligned_free(void *p) { hook_aligned_free(p); }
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
            if (is_target_process()) {
                ensure_init();
                // Hook main executable & already-loaded CRT IATs before mainCRTStartup runs
                install_process_hooks();
            }
            break;
        case DLL_THREAD_DETACH:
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
