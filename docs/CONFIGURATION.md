# Configuration reference

[Back to README](../README.md)

## Recommended settings

Use this branch only with Factorio 2.1.28 on x86-64 Windows. The [drop-in proxy](../README.md#quick-start) selects **`FA_ALL_OPT=1` by default** for Factorio. The tables show the effective defaults for that launch.

Set environment variables before starting Factorio. Individual settings take precedence over the preset in either direction.

- With no overrides, the proxy requests all twelve game optimizations.
- Set `FA_RADAR_SCAN=0` to leave sector selection to Factorio and keep the other settings.
- Set `FA_ALL_OPT=0` with no other optimization flags to run just the allocator.
- Set `FA_ALL_OPT=0` and `FA_CB_OPT=1` to enable only temporal control behavior prefetching.

Use `FA_STATS=1` to [check which hooks installed](TROUBLESHOOTING.md#compatibility-and-diagnostics). The preset leaves pool sizing, page allocation and all other allocator settings alone.

## Environment variables

### Pool and lifecycle

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` | Target budget (in GiB, `1`–`128`) of 1 GiB Huge / 2 MiB Large Page backing. `0` auto-sizes from available RAM (leaving ≥4 GiB headroom, capped at 60% RAM / 16 GiB) inside a 128 GiB virtual window with seamless 4 KiB demand-commit overflow. `-1` disables huge/large pages. |
| `FA_LAZY` | `1` | Materialize 1 GiB huge/large page slices lazily on demand (`1`) vs. locking `FA_POOL_GB` upfront in `DllMain` (`0`). |
| `FA_TRIM` | `1` | Give idle 2 MiB ranges of 4 KiB pages back to Windows when half of the used memory and at least 256 MiB became free (`0` keeps them for reuse). |
| `FA_FORCE_INIT` | `0` | Initialize the allocator and hook imports in another program. See [process detection](#process-detection). |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` set for child processes (`0` clears `FA_STATS` after init so child tools stay quiet). |
| `FA_STATS` | `0` | `1` prints 1 GiB/2 MiB/4 KiB backing, `meta` usage, `wrap-misses`, flags, and the top 25 arenas (with PE RVAs) to `stderr` and `OutputDebugStringA` on exit. `2` shows up to 128 arenas with a peak of at least four pool pages. |
| `FA_STATS_LOG` | `1` Factorio, `0` other | Automatically writes the `FA_STATS=2` report on exit to `%TEMP%\falloc\falloc_YYYYMMDD_HHMMSS_pid<PID>.log` and updates `%TEMP%\falloc\latest.log`. Set to `0` to disable file logging. |

### Allocation layout

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_UNWRAP` | `1` | Unwrap statically linked CRT/C++ frames (`HeapAlloc` ← `_malloc_base` ← `malloc` ← `operator new`) via `.pdata` (`0` disables). |
| `FA_SYM` | `1` | Group promoted allocations by the enclosing `.pdata` function and size class (`0` selects caller-PC bucketing). |
| `FA_PROMOTE` | `32` | Allocation threshold for promotion from a nursery to a dedicated arena. Slots over 1 KiB use one quarter of this threshold. The minimum is two and `0` disables promotion. |
| `FA_PC_SHIFT` | `8` | Caller-PC bucket width in bits (`8` gives 256-byte buckets) when `FA_SYM=0` or the executable has no exception directory. |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth for dedicated arenas (`0` fixed `64K`/`256K`, `1` up to 1 MiB, `2` up to 2 MiB). |
| `FA_FULL_RECYCLE` | `1` | Reclaim 100%-emptied dedicated slabs down to 0 (`1`) vs. keeping 1 cached slab (`0`). |
| `FA_RECYCLE_HYST` | `1` | Retain the single initial slab of tiny scratch arenas (`peak_pages <= min_slab_pages`) so `0→1→0` scratch sites never thrash `pool_lock`. |
| `FA_WTLS` | `1` | Lock-free `64 × 16` per-arena TLS magazine on worker threads only (`!tls_is_main`, up to 8256 bytes). |
| `FA_NEXT_FIT` | `1` | Keep allocating from the previous slab in slot order (`0` restarts from the lowest slab and lowest free slot every time). |
| `FA_ALIGN64` | `1` | 64-byte alignment for size classes at least 240 bytes (`2` starts at 192 bytes, `0` disables). |
| `FA_ODD64` | `1` | Odd-64-byte stride anti-aliasing for classes at least 512 bytes (`2` starts at 256 bytes, `0` keeps power-of-two coloring only). |
| `FA_COLOR` | `1` | Add a cache line to selected slot sizes. `FA_ODD64` also adjusts even cache-line strides. |
| `FA_SLACK_COLOR` | `1` | Zero-cost 64-byte base offset staggering inside natural slab/span tail slack. |
| `FA_COLOR_KB` | `4` | Reserved L1d coloring slack in KiB (`0`–`60`) on slabs at least 512 KiB. |
| `FA_EVEN_COLOR` | `1` | Apply `FA_COLOR_KB` only to even-64-byte and small (up to 160-byte) classes so odd-64-byte classes stay tightly packed. |
| `FA_A48` | `0` | Round 33–48-byte allocations up to 64 bytes (`0` uses dense 48-byte slots). |
| `FA_A600` | `1` | Round 577–608-byte allocations to 640 or 704 bytes depending on `FA_ODD64`. `0` uses 608-byte slots. |
| `FA_ALLOW_8B` | `0` | Pack 1–8-byte allocations into 8-byte slots (`0` uses 16-byte-aligned 16-byte slots to match Win64 ABI). |
| `FA_TIGHT` | `0` | Use 2128-byte and 4640-byte slots for the 2120-byte and 4640-byte classes. |

### Optional features

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_ALL_OPT` | `1` | Enable the Windows preset below. `FA_OPT_ALL` is an alias with lower priority. Setting this to `0` changes each optimization mode’s default to `0`. Individual values still take precedence. |
| `FA_CB_OPT` | `2` AMD, `1` elsewhere | Control behavior updates (`0` native, `1` temporal prefetch, `2` non-temporal body prefetch, `3` batching alone). See [control behavior prefetching](INTERNALS.md#control-behavior-prefetching-fa_cb_opt). |
| `FA_CB_SKIP` | `3` (`1` w/ `FA_RELAXED`) | Skip quiet circuit updates (`0` off, `1` relaxed two-segment without merge copy, `2` diagnostic shadow verifier, `3` vanilla-exact sorted merge). Requires an active `FA_CB_OPT` worker. |
| `FA_CB_PREFETCHW` | `1` | Allow the guarded state write hint in mode `2` on supported CPUs. |
| `FA_CB_BATCH` | `64` | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1` | `16` | Stage 0 lookahead distance in behaviors. |
| `FA_CB_D2` | `10` | Stage 1 lookahead distance in behaviors. |
| `FA_CB_D3` | `4` | Stage 2 lookahead distance in behaviors. |
| `FA_EN_OPT` | `1` | AVX2 demand mode when sparse replay is off (`0` off, `1` prefetch, `2` skip zero-demand blocks and prefetch, `3` skip zero-demand blocks without prefetch). |
| `FA_EN_SPARSE` | `1` | Full-power replay (`0` off, `1` replay with prefetch, `2` verify the log and run the dense update, `3` replay without prefetch). |
| `FA_EN_SPARSE_THRESH` | `25` | Maximum percentage of changed four-source blocks for replay (clamped to `1`–`100`). |
| `FA_EN_WINDOW` | `1` | Parallel demand calculation (`0` off, `1` two threads, `2` check predicted order without dispatch, `3` two threads with serial verification, `4` three threads, `5` four threads). |
| `FA_EN_WINDOW_MIN` | `4096` | Minimum total sources for parallel work across at least two eligible groups. Values below `1` become `1`. |
| `FA_EOL_OPT` | `2` | Main-thread entity prefetching (`0` off, `1` first six lists, `2` all eight, `3` all eight with deeper lookahead). |
| `FA_EOL_WIN` | `4` | Four-node inserter lookahead with state-dependent target and inventory or belt hints. Requires `FA_EOL_OPT=1` or `2` with inserters selected. |
| `FA_EOL_MASK` | `0` | Positive decimal or `0x` mask overriding the enabled mode's list selection. Bits 0 through 7 select inserters, assembling machines, furnaces, labs, asteroids, projectiles, asteroid collectors and radars, respectively. Zero uses the mode's lists. |
| `FA_RADAR_OPT` | `1` | BMI2 `PDEP` for `Util::mortonIndex` (`0` off, `1` in-place stub, `2` verify, `3` C detour). |
| `FA_RADAR_SCAN` | `4` | BMI2 sector selection in `Radar::scanSector` (`0` off, `1` ordered axes, `2` verify, `3` ordered axes with prefetch, `4` columns first, `5` columns first with prefetch). |
| `FA_CHART_BATCH` | `1` | Use existing chart queue capacity and batch clean entries. Requires BMI2 independently of radar. |
| `FA_AC_BLEND` | `2` | Limit collector arm scratch arrays to the rows the native selector can use. |
| `FA_AC_NURBS` | `1` | Evaluate quadratic collector arm points and tangents together. |

### Additional preset features

All switches below accept `0` to disable the feature. Setting `FA_ALL_OPT=0` clears the switch defaults. Thresholds and masks retain their defaults.

| Variable | Default | Behavior |
|---|---|---|
| `FA_CB_PREP` | `1` | Build the dispatch list in native order using a bitmap. Requires `FA_CB_SKIP=3`. Mode `2` compares with the sorted merge. |
| `FA_EN_LAZY` | `3` | Reuse demand for full, fully powered beacon groups on one network. Mode `2` rechecks buffer contents and the demand sum. |
| `FA_EN_LAZY_MIN` | `64` | Minimum group size in sources, clamped to 4–4096. |
| `FA_EOL_PRED` | `1` | Predict lab and thruster prefetch addresses from the previous traversal. Requires `FA_EOL_OPT=2`. Mode `2` counts prediction hits. |
| `FA_EOL_PRED_MASK` | `0` | Both loops by default. Select labs with `0x8` or thrusters with `0x1000`. Labs must also be selected by `FA_EOL_MASK`. |
| `FA_INS_STACKS` | `1` | Skip empty and repeated stacks in inserter searches. Mode `2` runs the native loop and checks that it passes the same stacks. |
| `FA_CRAFT_FLOW` | `1` | Cache validated indices for production statistics. Mode `2` checks native lookups. |
| `FA_CRAFT_ITEMS` | `1` | Shorten ingredient and output inventory checks. Mode `2` checks native results. |
| `FA_CRAFT_STEP` | `1` | Specialize fully powered electric ticks within a recipe. The game still handles starts and completions. Mode `2` checks predicted values. |
| `FA_ORBIT_SLOTS` | `1` | Reuse identical slot queries within one orbital logistics update. Mode `2` checks native counts. |
| `FA_HUB_COUNTS` | `1` | Combine requester totals with trash slots, preserving keys when a total can wrap. Mode `2` checks native counts. |
| `FA_AC_SPAWN` | `1` | Filter collectors in native order using cached positions and ranges. Mode `2` verifies candidates. |
| `FA_RADAR_QUEUE` | `1` | Reuse a queue of sector candidates in fully charted areas. Mode `2` checks against the column scan. Selects `FA_RADAR_SCAN=4` when unset. Other explicit scan modes disable the queue. |
| `FA_TL_SCHEDULE` | `1` | Promote costly groups from the tail of the transport queue and preserve output order. Mode `2` plans without reordering work. |
| `FA_TL_SCHED_WIN` | `256` | Look at up to this many trailing groups (1–256). |
| `FA_TL_SCHED_THRESH` | `64` | Promotion threshold (1–65536). |
| `FA_PACK_21` | `3` | Bit 0 adds exact 464- and 624-byte classes. Bit 1 uses a 320-byte stride at selected 256-byte allocation sites on supported executables. |
| `FA_REPACK` | `2` | Repack eligible inline inventory buffers on the first entity-list update. Mode `1` groups by list and size class. Mode `2` separates inventory fields as well. |

### Self-determinism and relaxed optimizations

Standard `version.dll` preserves **vanilla-exact determinism**: every tick produces the same simulation checksum as unmodded Factorio.

`version_relaxed.dll` (built with `-DFA_DEFAULT_RELAXED=1`) enables `FA_ALL_OPT=1` and `FA_RELAXED=1` by default for Factorio. Rename it to `version.dll` next to `factorio.exe`. You can also enable the same preset on the standard DLL by setting `FA_RELAXED=1`, or turn it off on `version_relaxed.dll` with `FA_RELAXED=0`.

Relaxed modes trade vanilla checksum compatibility for extra UPS while remaining **self-deterministic** (repeated runs on the same save produce identical checksums; address-independent modes also match across Standalone/Steam and Intel/AMD).

| Variable | Default | Vanilla checksum | Self-deterministic | Description |
| :--- | :---: | :---: | :---: | :--- |
| `FA_RELAXED` | `0` (`1` in `version_relaxed.dll`) | No | Yes | Enables the self-deterministic relaxed preset (`FA_CB_SKIP=1`, `FA_EOL_SORT=7`). Explicit flags override in either direction. |
| `FA_EOL_SORT` | `0` (`7` w/ `FA_RELAXED`) | No | Modes 4, 7, 8, 9: Yes (address-independent)<br>Modes 1, 2, 3, 5, 6: Address-dependent | Periodic staggered `EntityOrderList` radix sort. `0` off, `1` inserters by node address, `2` all 8 lists by node address, `3` inserters by target + node address (other 7 by address), `4` all 8 by 2D Morton (`pos.x, pos.y`), `5` all 8 by chunk Morton + node address, `6` diagnostic (mode 2 + QPC timing and inversion counters), `7` row-major `(cx, cy) + unitNumber` (skips Projectile and Radar; Asteroid uses position tie-break), `8` `unitNumber` only (skips Projectile and Radar), `9` row-major `(cy, cx) + unitNumber` (skips Projectile and Radar). |
| `FA_EOL_SORT_PERIOD` | `64` | — | Yes | Ticks between staggered sorts per list (clamped to `1`–`4096`). |

For `FA_EOL_WIN`, `FA_CHART_BATCH`, `FA_AC_BLEND` and `FA_AC_NURBS`, Windows supports only the listed mode and `0` (off). Other values disable that feature. These modes and `FA_CB_SKIP` / `FA_EOL_SORT` require a matching 2.1.28 code section. See [activation fields](TROUBLESHOOTING.md#compatibility-and-diagnostics).

The control behavior lookaheads are nonnegative and clamped to `D1 >= D2 >= D3`. Batches of length `D1` or less skip the pipeline.

The [energy options](INTERNALS.md#electric-networks) share AVX2 demand hooks. Sparse mode selects its own implementation. A parallel window can use the demand hooks even with `FA_EN_OPT=0`. To disable all energy changes and keep the other defaults, set `FA_EN_OPT=0`, `FA_EN_SPARSE=0`, `FA_EN_WINDOW=0` and `FA_EN_LAZY=0` together.

### Process detection

The proxy recognizes executable names starting with `factorio` (case insensitive). It checks each hook's layout at startup. The name check alone cannot verify the game version. Use this branch only with 2.1.28.

### Other Windows programs

The proxy normally skips allocator initialization and import hooks in other programs. For tests, `FA_FORCE_INIT=1` enables the allocator for those programs while leaving their game preset off unless explicitly requested.

## Differences from the Linux version

- The [Linux 2.1.28 branch](https://github.com/rsttls/factorio_alloc/tree/2.1.28) requires an explicit `FA_ALL_OPT=1`. Windows selects it automatically for Factorio.
- Both presets select control behavior prefetching by CPU vendor. Windows offers `FA_RELAXED=1` (`FA_CB_SKIP=1`, `FA_EOL_SORT=7`) via environment variable or the prebuilt `version_relaxed.dll`. Windows includes steady beacons and their verification mode. Linux’s experimental energy prefunding mode (`FA_EN_LAZY=1`) is excluded.
- Windows uses a DLL proxy and PE exception data. The Linux options `FA_HUGE_TEXT` and `FA_INHERIT` do not apply.
- Windows uses `FA_TRIM` to return idle pages automatically. The Linux game calls `malloc_trim`.
