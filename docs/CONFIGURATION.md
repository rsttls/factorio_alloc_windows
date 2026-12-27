# Configuration reference

[Back to README](../README.md)

## Environment variables

All optimal settings are enabled by default. Override them at runtime for tuning or profiling.

### Pool and lifecycle

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` | Target budget (in GiB, `1`–`128`) of 1 GiB Huge / 2 MiB Large Page backing. `0` auto-sizes from available RAM (leaving ≥4 GiB headroom, capped at 60% RAM / 16 GiB) inside a 128 GiB virtual window with seamless 4 KiB demand-commit overflow. `-1` disables huge/large pages. |
| `FA_LAZY` | `1` | Materialize 1 GiB huge/large page slices lazily on demand (`1`) vs. locking `FA_POOL_GB` upfront in `DllMain` (`0`). |
| `FA_TRIM` | `1` | Give idle 2 MiB ranges of 4 KiB pages back to Windows when half of the used memory and at least 256 MiB became free (`0` keeps them for reuse). |
| `FA_FORCE_INIT` | `0` | Set to `1` to force full 128 GiB pool initialization and IAT hooking even for non-`factorio*` process names. |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` set for child processes (`0` clears `FA_STATS` after init so child tools stay quiet). |
| `FA_STATS` | `0` | `1` prints 1 GiB/2 MiB/4 KiB backing, `meta` usage, `wrap-misses`, flags, and the top 25 arenas (with PE RVAs) to `stderr` and `OutputDebugStringA` on exit. `2` shows up to 128 arenas with a peak of at least four pool pages. |

### Allocation layout

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_UNWRAP` | `1` | Unwrap statically linked CRT/C++ frames (`HeapAlloc` ← `_malloc_base` ← `malloc` ← `operator new`) via `.pdata` (`0` disables). |
| `FA_SYM` | `1` | Group promoted allocations by the enclosing `.pdata` function and size class (`0` selects caller-PC bucketing). |
| `FA_PROMOTE` | `32` | Allocations before a `(size_class, caller_pc)` site promotes from nursery to a dedicated arena (`0` disables). |
| `FA_PC_SHIFT` | `8` | Caller-PC bucket width in bits (`8` gives 256-byte buckets) when `FA_SYM=0` or the executable has no exception directory. |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth for dedicated arenas (`0` fixed `64K`/`256K`, `1` up to 1 MiB, `2` up to 2 MiB). |
| `FA_FULL_RECYCLE` | `1` | Reclaim 100%-emptied dedicated slabs down to 0 (`1`) vs. keeping 1 cached slab (`0`). |
| `FA_RECYCLE_HYST` | `1` | Retain the single initial slab of tiny scratch arenas (`peak_pages <= min_slab_pages`) so `0→1→0` scratch sites never thrash `pool_lock`. |
| `FA_WTLS` | `1` | Lock-free `64 × 16` per-arena TLS magazine on worker threads only (`!tls_is_main`, up to 8256 bytes). |
| `FA_NEXT_FIT` | `1` | Keep allocating from the previous slab in slot order (`0` restarts from the lowest slab and lowest free slot every time). |
| `FA_ALIGN64` | `1` | 64-byte alignment for size classes at least 240 bytes (`2` starts at 192 bytes, `0` disables). |
| `FA_ODD64` | `1` | Odd-64-byte stride anti-aliasing for classes at least 512 bytes (`2` starts at 256 bytes, `0` keeps power-of-two coloring only). |
| `FA_COLOR` | `1` | Odd-64-byte stride coloring on power-of-two size classes (512 B – 32 KiB). `FA_ODD64` covers the same classes, so this only matters with `FA_ODD64=0`. |
| `FA_SLACK_COLOR` | `1` | Zero-cost 64-byte base offset staggering inside natural slab/span tail slack. |
| `FA_COLOR_KB` | `4` | Reserved L1d coloring slack in KiB (`0`–`60`) on slabs at least 512 KiB. |
| `FA_EVEN_COLOR` | `1` | Apply `FA_COLOR_KB` only to even-64-byte and small (up to 160-byte) classes so odd-64-byte classes stay tightly packed. |
| `FA_A48` | `0` | Round 33–48-byte allocations up to 64 bytes (`0` uses dense 48-byte slots). |
| `FA_A600` | `1` | Round 577–608-byte allocations to 640 or 704 bytes depending on `FA_ODD64`. `0` uses 608-byte slots. |
| `FA_ALLOW_8B` | `0` | Pack 1–8-byte allocations into 8-byte slots (`0` uses 16-byte-aligned 16-byte slots to match Win64 ABI). |
| `FA_TIGHT` | `0` | Use uncolored tight slots for 2120 B (2128 B) and 4640 B (4640 B) when enabled. |

### Optional features

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_ALL_OPT` | `0` | Convenience flag enabling all recommended Factorio 2.1.28 optimizations (`FA_CB_OPT=2`, `FA_EN_OPT=1`, `FA_EOL_OPT=2`, `FA_EN_SPARSE=1`, `FA_RADAR_OPT=1`, `FA_EN_WINDOW=1`, `FA_RADAR_SCAN=4`). Individual env vars override these defaults. |
| `FA_CB_OPT` | `0` | Control behavior worker mode (`0`–`3`, see [technical internals](INTERNALS.md#control-behavior-prefetching-fa_cb_opt)). |
| `FA_CB_PREFETCHW` | `1` | Enable the guarded `FA_CB_OPT=2` state write hint when supported. |
| `FA_CB_BATCH` | `64` | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1` | `16` | Stage 0 lookahead distance in behaviors. |
| `FA_CB_D2` | `10` | Stage 1 lookahead distance in behaviors. |
| `FA_CB_D3` | `4` | Stage 2 lookahead distance in behaviors. |
| `FA_EN_OPT` | `0` | Bit-identical AVX2 `ElectricSourceGroup::getDemand` / `useDemand` detours (`0`–`3`; `1` recommended). Requires AVX2. |
| `FA_EN_SPARSE` | `0` | Sparse full-power energy replay scoped to `ElectricNetworkManager::update` (`0` off, `1` replay with prefetch, `2` verify the log and run the dense update, `3` replay without prefetch). |
| `FA_EN_SPARSE_THRESH` | `25` | Maximum changed block percentage (`1`–`100`) for sparse replay. |
| `FA_EN_WINDOW` | `0` | Network-scoped parallel `getDemand` window via Win32 worker threads + `RtlWaitOnAddress` (`0` off, `1` two threads, `2` check predicted order without dispatch, `3` two threads with serial verification, `4` three threads, `5` four threads). |
| `FA_EN_WINDOW_MIN` | `4096` | Minimum total sources per window to dispatch in parallel. |
| `FA_EOL_OPT` | `0` | Synchronous main-thread AMAC inner-loop prefetch bridges (`1` = 6-list, `2` = 8-list recommended, `3` = 8-list deep). |
| `FA_EOL_MASK` | `0` | Optional bitmask override (decimal or `0x` hex, bits `0`–`7`) for `FA_EOL_OPT`. |
| `FA_RADAR_OPT` | `0` | BMI2 `PDEP` replacement for `Util::mortonIndex` (`1` = 47 B in-place stub recommended, `2` = diagnostic, `3` = detour). Requires BMI2. |
| `FA_RADAR_SCAN` | `0` | `Radar::scanSector` sector search geometry optimization (`1` = ordered, `2` = shadow verifier, `3` = ordered+pf, `4` = columns-first recommended, `5` = columns-first+pf). Requires BMI2. |

The lookaheads are nonnegative and ordered `D1 >= D2 >= D3`. Values outside this order are clamped. Batches of length `D1` or less skip the pipeline.

The energy options share AVX2 demand hooks. A window or sparse replay can activate the hooks even when `FA_EN_OPT=0`. Set `FA_EN_OPT=0`, `FA_EN_SPARSE=0` and `FA_EN_WINDOW=0` together to disable energy changes while keeping the other preset options.

Use `FA_STATS=2` to check the `[FA-WIN] opts` line at exit. The `on` fields show installed hooks. The `n` field counts entity bridges. In `FA_EN_SPARSE=2`, the `sp` counters compare recorded changes with the buffers at use time. In `FA_EN_WINDOW=3`, the `enw` counters compare parallel results with a serial scan before reuse. Check that `checked` is positive and `mismatch` is zero. Small networks may stay below `FA_EN_WINDOW_MIN`.

### Other Windows programs

By default, `factorio_alloc_windows` skips pool initialization and IAT hooking for non-`factorio*` processes. Set `FA_FORCE_INIT=1` to force initialization on another executable.

### Benchmark mode

```powershell
$env:FA_STATS = "1"
.\factorio.exe --benchmark save.zip --benchmark-ticks 1000 --benchmark-runs 3
```

## Differences from the Linux version

- `FA_HUGE_TEXT` does not exist. Windows cannot move parts of a loaded executable into large pages.
- `FA_INHERIT` does not exist; there is no `LD_PRELOAD` that child processes could inherit.
- The Linux game calls `malloc_trim` to give memory back; the Windows game has no such call. `FA_TRIM` does it automatically instead.
