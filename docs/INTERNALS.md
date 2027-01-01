# Technical internals

[Back to README](../README.md)

This branch targets Factorio 2.1.28 on x86-64 Windows. It shares the core allocator and control behavior prefetching with `main`. The [default preset](CONFIGURATION.md#optional-features) also enables ordered circuit skipping, electric network, entity, radar, chart and collector optimizations.

## Core allocator

- **Virtual pool.** The allocator tries to reserve 128 GiB of contiguous address space and retries with smaller windows if needed. With `VirtualAlloc2` and the lock-pages privilege, it can replace placeholders on demand in 1 GiB slices. It tries 1 GiB huge pages, then 2 MiB large pages, with 4 KiB demand-committed pages for overflow. Selected metadata can also use 2 MiB pages. See [huge-page configuration](HUGE_PAGES.md).
- **Call sites.** The unwrapper uses Windows x64 unwind data to look past static CRT and C++ frames such as `operator new` and `malloc`. It checks return sites and thread stack bounds, and caches wrapper information in a 16,384-entry table.
- **Allocation grouping.** New sites start in a shared nursery for their size class. The default promotion threshold is 32 allocations, or eight for slots larger than 1 KiB. With `FA_SYM=1`, sites in the same enclosing function and size class can share a dedicated arena using the PE exception directory (`.pdata`). The fallback groups caller addresses into 256-byte buckets by default.
- **Slabs.** Each pool page has a 32-byte `PageMeta`. Dedicated arenas grow slabs up to 2 MiB. Next-fit placement reuses the current slab before consulting a min-heap of available slabs. Empty slabs can be recycled, with the initial slab retained for small scratch arenas.
- **Workers and cache lines.** Worker threads cache up to 16 slots per bucket in 64 thread-local buckets. The DLL flushes them at thread exit. The allocator adjusts slot strides and slab starting offsets to distribute accesses across cache sets.
- **Trimming.** With `FA_TRIM=1`, the allocator can return idle 2 MiB ranges of ordinary pages to Windows when at least half the used memory and at least 256 MiB have become free. Large and huge pages remain allocated until exit.

## Windows startup

The `version.dll` proxy exports 17 version APIs and forwards calls to the system library. At process attach, it checks the [executable name](CONFIGURATION.md#process-detection) and redirects imports in the main executable and loaded runtime libraries. It supports the Windows heap APIs used by static CRT builds and allocation functions imported by dynamic CRT builds. Pre-existing blocks and private heaps continue to use Windows. `HeapSize` reports a pool block's slot size, which can exceed the requested size.

The game hooks use runtime type information, PE function ranges and instruction decoding. The installer checks the relevant layouts and prepares each group of patch sites before writing. Generated bridges and trampolines become executable after construction. Install the proxy before launch so simulation threads are not running during these changes.

Five paths depend on the 2.1.28 Win64 PE layout. Before any code patches, the installer checks the image size, executable range and fingerprint of the relocation-free `.text` section. It uses image-relative addresses with the loaded base. A mismatch disables those five paths together. The original decoded hooks remain independent.

## Control behavior prefetching (`FA_CB_OPT`)

The default mode replaces the virtual table entry for `ControlBehaviorManager::update` with a batched, three-stage prefetch pipeline. Before making that change, a small interpreter runs the decoded native update on synthetic behavior lists. It checks update order, arguments and batch completion. If validation fails, the original worker stays active and the allocator prints a warning even with statistics off.

### Pipeline and dispatch

- **Batching.** Each worker claims up to `FA_CB_BATCH` behaviors (64 by default) at a time with an atomic increment, reducing contention on the shared index. The original finish routine runs for each claim, and the order of behaviors within a claim stays the same.
- **Stage 0 (`D1=16`).** Prefetches the behavior at that lookahead distance into the cache.
- **Stage 1 (`D2=10`).** Reads the behavior's vtable, takes the distance to the start of the object from the type information, and prefetches its body. The worker reuses the last lookup across adjacent behaviors and keeps a 128-entry thread-local vtable cache.
- **Stage 2 (`D3=4`).** Prefetches the connected red and green wire networks for behaviors whose wire layout was decoded.

Batches with at most `D1` behaviors skip the pipeline and use regular virtual dispatch.

### Modes

| `FA_CB_OPT` | Behavior |
| :---: | :--- |
| `0` | Original Factorio worker. |
| `1` | Default outside AMD. Batched prefetching, using temporal `PREFETCHT0` hints for the behavior body. |
| `2` | Default on AMD. Batched prefetching using non-temporal `PREFETCHNTA` body reads and temporal pointer and network hints. |
| `3` | Batching alone, a baseline for measuring the effect of prefetching. |

### Mode 2 state write hints

Mode 2 can replace the last body read hint with a write hint (`PREFETCHW`) at the state byte of the behavior. This requires CPU support for `PRFCHW` and a decoded state offset between `0x1c0` and `0x1ff`, at least 64 bytes after each wire field. Otherwise the read hint is used. Set `FA_CB_PREFETCHW=0` to disable the write hint.

### Ordered skipping

`FA_CB_SKIP=3` groups eligible behaviors by circuit network. Network changes wake connected behaviors. The table is rebuilt after relevant edits, changes to the manager or its list, and discontinuities in the tick sequence. The edit hooks cover native setters, Lua writers and input actions. Unknown and busy behaviors run every tick. Idle combinators still consume energy.

`FA_CB_PREP=1` combines always-active and woken indices in a bitmap and enumerates them in the original order. If the count differs from the expected total, dispatch falls back to the sorted merge.

## Electric networks

The energy hooks require AVX2 and matching `ElectricSourceGroup::getDemand` and `useDemand` implementations. The default settings work together.

- `FA_EN_OPT=1` selects prefetching for the dense demand path. Four-source calculations keep multiplication and addition separate under partial power to preserve Factorio's rounding.
- `FA_EN_SPARSE=1` records changed blocks during demand calculation. At full power, eligible groups can update just those blocks. If the log is unavailable, the inputs change or more than 25% of the blocks change, the group can fall back to a dense update.
- `FA_EN_WINDOW=1` divides demand calculations between the calling thread and one helper. A window needs at least two eligible groups with non-overlapping buffers and at least 4,096 sources by default. Work is assigned largest group first. The caller consumes results in game traversal order and rechecks the input ranges before reuse.
- `FA_EN_LAZY=3` reuses the measured demand of full beacon groups after a full-power update. The cache tracks the source range, prototype, drain and limit. Membership, network and energy edits invalidate cached results. Partial power falls back to regular updates.

The SIMD and scalar paths preserve MSVC clamp operand order and the ordered comparison with the minimum factor.

Sparse replay, steady beacons and parallel windows share a single worker claim within `ElectricNetworkManager::update`. They can request the shared demand hooks independently. See [diagnostic counters](TROUBLESHOOTING.md#verifying-energy-updates) for verification modes.

## Entity updates

With `FA_EOL_OPT=2`, the installer checks eight entity update loops. Each bridge prefetches upcoming nodes and entity data while updates stay on the main thread. A positive `FA_EOL_MASK` selects a subset using the [documented bit positions](CONFIGURATION.md#optional-features). If any selected loop fails validation, the group stays native.

`FA_EOL_PRED=1` adds the thruster loop and predicts addresses for lab and thruster prefetches. Only the live iterator determines which entities run. The relaxed sort schedule uses the map’s entity tick and surface index.

`FA_EOL_WIN=4` follows a four-node inserter window, rereading live links after each update. It selects a target using the pickup flag, held count and current stack size. Known belt and crafting-machine targets get an additional hint for the transport line or inventory. Updates always use the Win64 receiver and mutable iterator.

## Chart batching and collector arms

`FA_CHART_BATCH=1` hooks the inner request method, leaving sharing to the original caller. It handles duplicates and inserts at the correct end of an existing MSVC deque. Growth and bucket creation stay native. The drain hook runs after the game sets its budget. It refreshes timestamps and clears pending bits for consecutive clean entries, leaving the last item and all dirty work to the game.

`FA_AC_BLEND=2` reduces both scratch vectors before allocation using the two single-precision expansion counts. It keeps native selection, tie handling and deallocation. `FA_AC_NURBS=1` specializes interior points of validated quadratic curves with three to 64 control points. It preserves the native sequence of float and double rounding operations and leaves adaptive stepping in the original loop. Unsupported inputs resume the original instructions.

## Radar

Both radar hooks require BMI2. On Windows, `FA_RADAR_OPT=1` replaces `Util::mortonIndex` with a `PDEP` implementation that interleaves coordinate bits. `FA_RADAR_SCAN=4` searches chart columns in `Radar::scanSector` and breaks ties in Factorio's ring order. A hole in the chart can trigger a retry in ring order. Invalid pending-sector ranges fall back to the original search.

The [Factorio correctness scenario](../tests/README.md#factorio-2128-correctness-checks) compares selected energy values, research progress and radar events against unmodified Windows Factorio.
