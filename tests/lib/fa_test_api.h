// Types of the functions that fa_testing.c adds to the library
#ifndef FA_TEST_API_H
#define FA_TEST_API_H

#include <stdint.h>

typedef struct {
    uint64_t pool_live_pages;  // 64 KiB pages in use
    uint64_t pool_high_water;  // pages that were ever in use
    uint64_t pool_committed;   // bytes of 4 KiB pages that are committed
    uint64_t next_arena;
    uint64_t os_count;         // blocks outside of the pool
} FaTestInfo;

// Settings of FA_CB_OPT and what the allocator found in the image
typedef struct {
    int      mode, prefetchw, batch, d1, d2, d3;
    int      installed, write_state;
    uint32_t begin, end, tick, out, stride, atomic, vt_idx;
    int32_t  delta;
    uint32_t red, green, state;
} FaTestCb;

#endif
