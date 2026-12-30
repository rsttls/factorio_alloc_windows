#ifndef FA_COMPILER_H
#define FA_COMPILER_H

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
  #define FA_WORKER_FN     FA_NOINLINE
  #define FA_AVX2_FN       FA_NOINLINE
  #define FA_AVX2_INLINE   static __forceinline
  #define FA_BMI2_FN       FA_NOINLINE
  #define FA_BMI2_INLINE   static __forceinline
#else
  // GCC inlines nothing that may use AVX into the hooks, which are built without it
  #define FA_INLINE        static inline __attribute__((always_inline, target("no-avx")))
  #define FA_NOINLINE      __attribute__((noinline))
  #define FA_WORKER_FN     __attribute__((noinline, target("no-avx")))
  #define FA_AVX2_FN       __attribute__((noinline, target("avx2")))
  #define FA_AVX2_INLINE   static inline __attribute__((always_inline, target("avx2")))
  #define FA_BMI2_FN       __attribute__((noinline, target("bmi2")))
  #define FA_BMI2_INLINE   static inline __attribute__((always_inline, target("bmi2")))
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

static int fa_default_cb_mode(void) {
    // Match Linux's AuthenticAMD selection.
#if defined(_MSC_VER) && !defined(__clang__)
    int r[4];
    __cpuid(r, 0);
    uint32_t b = r[1], c = r[2], d = r[3];
#else
    uint32_t a = 0, b, c = 0, d;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
#endif
    return (b == 0x68747541U && d == 0x69746e65U && c == 0x444d4163U) ? 2 : 1;
}

static int fa_has_prefetchw(void) {
#if defined(_MSC_VER) && !defined(__clang__)
    int r[4];
    __cpuid(r, (int)0x80000000U);
    if ((uint32_t)r[0] < 0x80000001U) return 0;
    __cpuid(r, (int)0x80000001U);
    return (r[2] >> 8) & 1;
#else
    uint32_t a = 0x80000000U, b, c = 0, d;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (a < 0x80000001U) return 0;
    a = 0x80000001U;
    c = 0;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (int)((c >> 8) & 1U);
#endif
}

// Only used after the check above
FA_INLINE void fa_prefetch_write(const void *p) {
#if defined(_MSC_VER) && !defined(__clang__)
    _m_prefetchw(p);
#else
    // A portable build can turn the builtin into a read
    __asm__ volatile ("prefetchw %0" : : "m"(*(const char *)p));
#endif
}

FA_INLINE void fa_prefetch_t0(const void *p) {
#ifdef _MSC_VER
    _mm_prefetch((const char *)p, _MM_HINT_T0);
#else
    __builtin_prefetch(p, 0, 3);
#endif
}

FA_INLINE void fa_prefetch_nta(const void *p) {
#ifdef _MSC_VER
    _mm_prefetch((const char *)p, _MM_HINT_NTA);
#else
    __builtin_prefetch(p, 0, 0);
#endif
}

// Plain static inline (no target("no-avx")) so AVX2/BMI2 functions can also call these safely
static inline uint64_t fa_rdtsc(void) {
#ifdef _MSC_VER
    return __rdtsc();
#else
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
#endif
}

static inline uint32_t fa_simd_atomic_load_u32_acq(volatile uint32_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    uint32_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static inline uint32_t fa_simd_atomic_load_u32_seqcst(volatile uint32_t *p) {
#ifdef _MSC_VER
    return (uint32_t)_InterlockedOr((volatile long *)p, 0L);
#else
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
#endif
}

static inline void fa_simd_atomic_store_u32_rel(volatile uint32_t *p, uint32_t v) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    *p = v;
    _ReadWriteBarrier();
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

static inline void fa_simd_atomic_store_u32_seqcst(volatile uint32_t *p, uint32_t v) {
#ifdef _MSC_VER
    (void)_InterlockedExchange((volatile long *)p, (long)v);
#else
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
#endif
}

static inline void fa_simd_atomic_store_u32_relaxed(volatile uint32_t *p, uint32_t v) {
#ifdef _MSC_VER
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

static inline uint32_t fa_simd_atomic_fetch_add_u32_seqcst(volatile uint32_t *p, uint32_t add) {
#ifdef _MSC_VER
    return (uint32_t)_InterlockedExchangeAdd((volatile long *)p, (long)add);
#else
    return __atomic_fetch_add(p, add, __ATOMIC_SEQ_CST);
#endif
}

static inline int32_t fa_simd_atomic_load_i32_acq(volatile int32_t *p) {
#ifdef _MSC_VER
    _ReadWriteBarrier();
    int32_t v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static inline uint64_t fa_simd_atomic_fetch_add_u64_relaxed(volatile uint64_t *p, uint64_t add) {
#ifdef _MSC_VER
    return (uint64_t)_InterlockedExchangeAdd64((volatile long long *)p, (long long)add);
#else
    return __atomic_fetch_add(p, add, __ATOMIC_RELAXED);
#endif
}

static inline uint64_t fa_simd_atomic_load_u64_relaxed(volatile uint64_t *p) {
#ifdef _MSC_VER
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static inline uint8_t fa_simd_atomic_load_u8_relaxed(volatile uint8_t *p) {
#ifdef _MSC_VER
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static int fa_has_avx2(void) {
#if defined(_MSC_VER) && !defined(__clang__)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuid(r, 1);
    if ((r[2] & (1 << 27)) == 0) return 0; // OSXSAVE
    unsigned __int64 xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6ULL) != 0x6ULL) return 0; // XMM + YMM state
    __cpuidex(r, 7, 0);
    return (r[1] >> 5) & 1; // AVX2
#else
    uint32_t a = 0, b, c = 0, d;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (a < 7U) return 0;
    a = 1U; c = 0U;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if ((c & (1U << 27)) == 0U) return 0;
    uint32_t xlo, xhi;
    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    if ((xlo & 0x6U) != 0x6U) return 0;
    a = 7U; c = 0U;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (int)((b >> 5) & 1U);
#endif
}

static int fa_has_bmi2(void) {
#if defined(_MSC_VER) && !defined(__clang__)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuidex(r, 7, 0);
    return (r[1] >> 8) & 1; // BMI2
#else
    uint32_t a = 0, b, c = 0, d;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (a < 7U) return 0;
    a = 7U; c = 0U;
    __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (int)((b >> 8) & 1U);
#endif
}

#endif
