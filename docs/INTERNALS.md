# Technical internals

[Back to README](../README.md)

## Core allocator

- **Unified 128 GiB virtual pool (`VirtualAlloc2`).** Reserves a 1 GiB-aligned 128 GiB contiguous placeholder window (`MEM_RESERVE_PLACEHOLDER`), then lazily materializes 1 GiB slices on demand (`FA_LAZY=1`) with `MEM_EXTENDED_PARAMETER_NONPAGED_HUGE` (`0x10`) for true 1 GiB PDPE huge pages. If physical RAM is fragmented or `FA_POOL_GB` is reached, slices step down to 2 MiB large pages (1 GiB / 256 MiB placeholder slices) and lazy 2 MiB demand-committed 4 KiB overflow. Hot metadata (`page_metas`, `pc_table`, and a 16 MiB `meta_lp_pool` prefix) is also backed by 2 MiB large pages. Locks use `ntdll!RtlWaitOnAddress` sleeping futexes with off-lock slab allocation and slice materialization. Falls back to `VirtualAlloc(MEM_LARGE_PAGES)` or pure 4 KiB demand-commit when `SeLockMemoryPrivilege` is unavailable.
- **Loader-lock-safe privilege enablement.** Enables `SeLockMemoryPrivilege` via `ntdll!RtlAdjustPrivilege(4, ...)` instead of `advapi32!LookupPrivilegeValueA`, avoiding RPC calls to `lsass.exe` inside `DllMain` and removing any `advapi32.lib` link dependency.
- **Portable `.pdata` `UNWIND_INFO` call-site unwrapper.** Decodes statically linked MSVC CRT wrapper deltas (`operator new` → `malloc` → `_malloc_base` → `HeapAlloc`) once via `RtlLookupFunctionEntry` (including PGO chained `RUNTIME_FUNCTION`s), verifies return-site epilogue patterns, and bounds-checks against inline TEB stack limits (`NtCurrentTeb()`), caching results in a 16,384-entry `wrap_cache` with zero hardcoded offsets or PDBs.
- **Zero-dependency PE IAT hooker and `version.dll` proxy.** Patches `factorio.exe` (and already-loaded CRT DLLs) Import Address Tables in `DllMain(DLL_PROCESS_ATTACH)` for both static `/MT` Win32 Heap APIs (`HeapAlloc`, `HeapReAlloc`, `HeapFree`, `HeapSize`) and dynamic `/MD` UCRT/C++ CRT APIs, forwarding pre-hook and private-heap pointers back to Windows. `HeapSize` returns the slot size, which can be larger than the requested size. The `_aligned_*` functions of a dynamic CRT are not replaced; their memory comes from the pool through the CRT's `HeapAlloc`. Skips pool initialization and IAT hooking for non-`factorio*` processes unless `FA_FORCE_INIT=1`. Building with `-DFA_PROXY_VERSION` exports all 17 `version.dll` APIs (lazily loading `%SystemRoot%\System32\version.dll` outside the loader lock).
- **Call-site promotion and function grouping.** Cold singleton sites (`< 32` allocations) pack into per-class nursery arenas, while high-volume sites promote into dedicated arenas (up to 8,192), plus reserved power-of-two aligned arenas (128 B – 32 KiB). With `FA_SYM=1`, promoted sites of the same size class are grouped by their enclosing function from the PE exception directory (`.pdata`), co-locating paired allocations in the same constructor. With `FA_SYM=0`, caller PCs are shifted by `FA_PC_SHIFT` (8 bits = 256 B buckets). A 2 KiB TLS lookaside cache keeps lookups off L2/L3.
- **Compact 32-byte `PageMeta`, slabs and trimming.** Dedicated arenas grow slabs geometrically from 64 KiB up to 2 MiB (64 KiB base quantum), always picking the lowest physical slab (exact binary min-heap) and lowest free bitmap bit when switching slabs, while next-fit (`FA_NEXT_FIT=1`) keeps filling the previous slab in slot order. Each arena's heap reserves room for every live slab when the slab is created, so a free never needs to allocate memory. A slab's slot bitmap is freed together with its pages when recycled. Single-slab recycle hysteresis (`FA_RECYCLE_HYST=1`) retains the initial slab of tiny `0→1→0` scratch arenas. When half of the used memory and at least 256 MiB became free, idle 2 MiB ranges of 4 KiB pages go back to Windows (`FA_TRIM=1`); 1 GiB and 2 MiB large pages stay until process exit.
- **Lock-free worker TLS magazine and coloring.** Worker threads (`!tls_is_main`) get a lock-free `64 × 16` per-arena TLS magazine (`FA_WTLS=1`, flushed in `DllMain(DLL_THREAD_DETACH)`) for allocations up to 8,256 bytes. Size classes `>= 240 B` are 64-byte aligned (`FA_ALIGN64=1`), classes `>= 512 B` use odd multiples of 64 bytes (`FA_ODD64=1`), and even-64B / small (`<= 160 B`) `>= 512 KiB` slabs reserve 4 KiB of coloring slack (`FA_COLOR_KB=4`, `FA_EVEN_COLOR=1`).

## Control behavior prefetching (`FA_CB_OPT`)

This optional accelerator replaces `ControlBehaviorManager::update` of Factorio 2.x with a batched, three-stage AMAC (Asynchronous Memory Access Chaining) prefetch pipeline. It is off by default, and its effect has not been measured on Windows yet.

No PDB and no fixed addresses are needed. The class is found by its C++ type information (RTTI), and the machine code of its update function is decoded to recover the field offsets and virtual-table index. Only the entry in the virtual table is replaced; the code of the game stays as it is. Before replacing it, a small interpreter runs the native function on made-up behavior lists. It has to update every behavior once and in order, finish each claimed batch with the same arguments as the replacement, and do nothing else. A game version that changes any of this is not replaced. If `FA_CB_OPT` is enabled and the update function is not supported, the allocator prints `[FA-WIN] warn: FA_CB_OPT has no effect, the update function of this program is not supported` to `stderr` at startup even without `FA_STATS=1`. Factorio 1.1 has no matching manager update function.

### Pipeline and dispatch

- **Batching.** Each worker claims up to `FA_CB_BATCH` behaviors (64 by default) at a time with an atomic increment, reducing contention on the shared index. The original finish routine runs for each claim, and the order of behaviors within a claim stays the same.
- **Stage 0 (`D1=16`).** Prefetches the behavior at that lookahead distance into the cache.
- **Stage 1 (`D2=10`).** Reads the behavior's vtable, takes the distance to the start of the object from the type information, and prefetches its body. The worker reuses the last lookup across adjacent behaviors and keeps a 128-entry thread-local vtable cache.
- **Stage 2 (`D3=4`).** Prefetches the connected red and green wire networks for behaviors whose wire layout was decoded.

Batches with at most `D1` behaviors skip the pipeline and use regular virtual dispatch.

### Modes

| `FA_CB_OPT` | Behavior |
| :---: | :--- |
| `0` | Original Factorio worker (default). |
| `1` | Batched prefetching, using temporal `PREFETCHT0` hints for the behavior body. |
| `2` | Batched prefetching, using non-temporal `PREFETCHNTA` body reads and temporal pointer and network hints. |
| `3` | Batching alone, a baseline for measuring the effect of prefetching. |

### Mode 2 state write hints

Mode 2 can replace the last body read hint with a write hint (`PREFETCHW`) at the state byte of the behavior. This requires CPU support for `PRFCHW` and a decoded state offset between `0x1c0` and `0x1ff`, at least 64 bytes after each wire field. Otherwise the read hint is used. Set `FA_CB_PREFETCHW=0` to disable the write hint.
