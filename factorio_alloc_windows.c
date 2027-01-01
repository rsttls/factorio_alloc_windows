// ============================================================================
// factorio_alloc_windows.c — Standalone Windows x64 Allocator for Factorio
// Unity build entry point including modular components from src/.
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
#include <float.h>
#include <immintrin.h>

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

#include "src/fa_compiler.h"
#include "src/fa_types.h"
#include "src/fa_unwrap.c"
#include "src/fa_sym.c"
#include "src/fa_pool.c"
#include "src/fa_factorio.c"
#include "src/fa_2128.c"
#include "src/fa_cb_skip.c"
#include "src/fa_cb.c"
#include "src/fa_en.c"
#include "src/fa_eol_sort.c"
#include "src/fa_eol.c"
#include "src/fa_radar.c"
#include "src/fa_radar_scan.c"
#include "src/fa_ac.c"
#include "src/fa_chart_batch.c"
#include "src/fa_craft_flow.c"
#include "src/fa_orbit_slots.c"
#include "src/fa_craft_items.c"
#include "src/fa_hub_counts.c"
#include "src/fa_craft_step.c"
#include "src/fa_ins_stacks.c"
#include "src/fa_tl_schedule.c"
#include "src/fa_ac_spawn.c"
#include "src/fa_alloc.c"
#include "src/fa_repack.c"
#include "src/fa_hooks.c"
#include "src/fa_dll.c"
