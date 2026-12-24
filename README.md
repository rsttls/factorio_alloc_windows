# factorio_alloc_windows

A standalone, zero-dependency Windows x64 memory allocator engineered specifically to maximize **Factorio UPS** on large megabases and overhaul mods (Space Exploration, Space Age, Krastorio 2, Pyanodons).

In large Factorio saves, steady-state simulation ticks spend very little time inside `malloc`/`free`—they are overwhelmingly **L3/DRAM latency bound** (often ~0.3–0.4 IPC during pointer-chasing across gigabytes of entities, fluid boxes, belts, and electric networks). `factorio_alloc_windows` is the native Windows x64 port of Linux `factorio_alloc`, eliminating TLB pressure with **true `1 GiB` Huge Pages**, isolating hot entity types from passive map objects and load-time churn, and eliminating cache-set aliasing—delivered as a drop-in `version.dll` proxy that requires no injector or third-party hooking library.

> **Disclaimer:** Everything in this repository has been "vibe coded" using **Google's Gemini Carbon and Gemini Neon**. Treat this as an experimental prototype and proof of concept rather than battle-tested production software. I put this together because AI has recently made huge advancements in math and reasoning—not just in headline releases from Anthropic and other AI companies, but also in what I've seen commercially available models pull off at my university. This might be the fastest allocator for Factorio yet, or there might still be plenty of room to push it even further—nobody really knows, but it turns out modern AI is pretty great at this kind of low-level systems optimization.

## Benchmark Results

All benchmarks below were run in a single matched session (with 45-second thermal cooldowns between runs) comparing three configurations on Windows 11:
- **Stock Windows Heap** (standard `HeapAlloc` without `version.dll`)
- **`factorio_alloc_windows` — Standard Pages (`4 KiB`, `FA_POOL_GB=-1`)**
- **`factorio_alloc_windows` — Huge Pages (`1 GiB` Huge Pages, default `FA_POOL_GB=0`, `FA_LAZY=1`)**

---

### Machine 1: AMD Ryzen 7 5800H (Laptop, Zen 3, 16 MiB L3, 38 GiB RAM, Windows 11 Build 26100, HVCI/VBS Enabled)

#### Factorio 1.1.110 — Space Exploration Megabase (`fse.zip`)

**Short Run (`3 × 1000` ticks, checksum `1055561346`):**

| Allocator | Run 1 / 2 / 3 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. Stock Windows |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Stock Windows Heap** | `11.32 / 11.58 / 11.43` | 11.444 ms | 87.38 UPS | 10.23 ms | baseline |
| **`factorio_alloc_windows` — Standard Pages (4 KiB)** | `10.35 / 10.30 / 10.35` | 10.333 ms | 96.77 UPS | 8.93 ms | **+10.7% UPS** |
| **`factorio_alloc_windows` — Huge Pages (1 GiB)** | **`9.66 / 9.58 / 10.76`** | **9.999 ms** | **100.01 UPS** | **8.38 ms** | **+14.5% UPS** |

> **Note:** The Long Run (`2 × 10000` ticks) results below were measured prior to the 4-way set-associative `wrap_cache` + `/MT` build update and need to be retested.

**Long Run (`2 × 10000` ticks, checksum `1638763765`):**

| Allocator | Run 1 / 2 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. Stock Windows |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Stock Windows Heap** | `13.83 / 14.02` | 13.921 ms | 71.83 UPS | 10.65 ms | baseline |
| **`factorio_alloc_windows` — Standard Pages (4 KiB)** | `12.51 / 12.07` | 12.292 ms | 81.35 UPS | 9.43 ms | +13.3% UPS |
| **`factorio_alloc_windows` — Huge Pages (1 GiB)** | **`9.22 / 9.18`** | **9.200 ms** | **108.70 UPS** | **7.89 ms** | **+51.3% UPS** |

*(Peak-live memory on `fse.zip` was `4,696 MiB` backed by `5.00 GiB` of true `1 GiB` Huge Pages and `11.3 MiB` of `2 MiB`-large-page metadata across `3,190` dedicated arenas, with `0.0 MiB` leaked on exit.)*

#### Factorio 2.0.73 — Space Age 2M ESPM Megabase (`dmb_main_research_prod.zip`)

Run with `--benchmark-verbose all`, reporting steady-state ticks omitting the first 60 warmup ticks (matching `abucnasty/factorio-benchmarks`):

**Short Run (`3 × 1060` ticks, steady-state `60..1059`, checksum `2782012725`):**

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. Stock Windows |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock Windows Heap** | 25.538 ms (`745 µs`) | 39.16 UPS | 13,721 µs | 2,614 µs | 2,929 µs | 1,983 µs | 1,469 µs | baseline |
| **`factorio_alloc_windows` — Standard Pages (4 KiB)** | 23.175 ms (`301 µs`) | 43.15 UPS | 12,232 µs | 2,577 µs | 2,879 µs | 1,829 µs | 1,402 µs | **+10.2% UPS** |
| **`factorio_alloc_windows` — Huge Pages (1 GiB)** | **21.647 ms (`485 µs`)** | **46.20 UPS** | **11,395 µs** | **2,514 µs** | **2,797 µs** | **1,648 µs** | **1,274 µs** | **+18.0% UPS** |

> **Note:** The Long Run (`2 × 10000` ticks) results below were measured prior to the 4-way set-associative `wrap_cache` + `/MT` build update and need to be retested.

**Long Run (`2 × 10000` ticks, steady-state `60..9999`, checksum `1927952883`):**

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. Stock Windows |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock Windows Heap** | 29.863 ms (`110 µs`) | 33.49 UPS | 18,116 µs | 2,844 µs | **2,595 µs** | 1,933 µs | 1,451 µs | baseline |
| **`factorio_alloc_windows` — Standard Pages (4 KiB)** | 27.563 ms (`106 µs`) | 36.28 UPS | 16,406 µs | 2,805 µs | 2,619 µs | 1,821 µs | **1,395 µs** | +8.3% UPS |
| **`factorio_alloc_windows` — Huge Pages (1 GiB)** | **25.905 ms (`13 µs`)** | **38.60 UPS** | **15,189 µs** | **2,727 µs** | 2,666 µs | **1,644 µs** | 1,407 µs | **+15.3% UPS** |

*(High-water usage on `dmb_main_research_prod.zip` over `2 × 10000` ticks was `7,425 MiB` vs. `7,412 MiB` peak-live across `3,142` dedicated arenas—fitting 100% inside `8.00 GiB` of true `1 GiB` Huge Pages with `9.8 MiB` of `2 MiB`-large-page metadata, `0.0 MiB` leaked on exit, and a `13 µs` spread between the two 10,000-tick runs.)*

## How It Works

1. **Unified 128 GiB Virtual Window + Lazy `1 GiB` Huge Page Slicing (`VirtualAlloc2`):**
   Reserves a `1 GiB`-aligned `128 GiB` contiguous placeholder window (`MEM_RESERVE_PLACEHOLDER`), then lazily materializes `1 GiB` slices on demand (`FA_LAZY=1`) using `VirtualAlloc2` with `MemExtendedParameterAttributeFlags = MEM_EXTENDED_PARAMETER_NONPAGED_HUGE` (`0x10`) for true `1 GiB` PDPE huge pages. If physical RAM is fragmented or the `FA_POOL_GB` budget is reached, slices step down cleanly to `2 MiB` large pages (`1 GiB` / `256 MiB` `MEM_LARGE_PAGES` placeholder slices) and lazy `2 MiB` demand-committed `4 KiB` overflow—eliminating upfront `DllMain` compaction stalls while keeping working sets inside `1 GiB` TLB entries. Hot allocator metadata (`page_metas`, `pc_table`, and a `16 MiB` `meta_lp_pool` prefix) is also backed by `2 MiB` large pages, and locks use `ntdll!RtlWaitOnAddress` sleeping futexes with off-lock slab allocation and slice materialization so worker threads never stall on `pool_lock` or `arena->lock` while a slice commits. Automatically falls back to `VirtualAlloc(MEM_LARGE_PAGES)` or pure `4 KiB` demand-commit when `SeLockMemoryPrivilege` is unavailable.
2. **Loader-Lock-Safe Privilege Enablement:**
   Enables `SeLockMemoryPrivilege` via `ntdll!RtlAdjustPrivilege(4, ...)` instead of `advapi32!LookupPrivilegeValueA`, avoiding RPC calls to `lsass.exe` inside `DllMain` and removing any `advapi32.lib` link dependency.
3. **Portable `.pdata` `UNWIND_INFO` Call-Site Unwrapper:**
   Windows Factorio statically links the MSVC CRT (`/MT`), funneling allocations through `operator new` → `malloc` → `_malloc_base` → `HeapAlloc`. `factorio_alloc_windows` decodes each wrapper's stack frame delta once via `RtlLookupFunctionEntry` (including PGO chained `RUNTIME_FUNCTION`s), verifies return-site epilogue patterns, and bounds-checks against inline TEB stack limits (`NtCurrentTeb()`), caching results in a `16,384`-entry 4-way set-associative `hash64` `wrap_cache` with wrapper-slot pinning (~3 ns steady-state with zero hardcoded offsets or PDBs).
4. **Zero-Dependency PE IAT Hooker + Drop-In `version.dll` Proxy (Allow-Listed):**
   Patches `factorio.exe` (and already-loaded CRT DLLs) Import Address Tables in `DllMain(DLL_PROCESS_ATTACH)` for both static `/MT` Win32 Heap APIs (`HeapAlloc`, `HeapReAlloc`, `HeapFree`, `HeapSize`) and dynamic `/MD` UCRT/C++ CRT APIs, safely forwarding pre-hook and private-heap pointers back to Windows. `HeapSize` returns the slot size, which can be larger than the requested size. The `_aligned_*` functions of a dynamic CRT are not replaced, their memory comes from the pool through the `HeapAlloc` of the CRT. Skips pool initialization and IAT hooking completely for non-`factorio*` processes (unless `FA_FORCE_INIT=1`). Compiling with `-DFA_PROXY_VERSION` exports all 17 `version.dll` APIs (lazily loading `%SystemRoot%\System32\version.dll` outside the loader lock) so you can drop `version.dll` straight into `Factorio\bin\x64\` with no injector.
5. **Call-Site Promotion + Function Grouping + L1d TLS Cache:**
   Cold singleton sites (`< 32` allocations) pack tightly into per-class nursery arenas, while high-volume entity constructors, Lua GC pools, and temporary load-time churn sites promote into dedicated type-homogeneous arenas (up to `8,192`), plus dedicated power-of-two aligned arenas (`128 B`–`32 KiB`). With `FA_SYM=1` promoted sites of the same size class are grouped by the function around the call. Its bounds come from the exception directory (`.pdata`) that every x64 executable has, so no PDB is needed. This co-locates paired allocations within the same constructor (such as Left & Right `TransportLine` lanes of a `TransportBelt`) while keeping distinct entity loaders isolated. With `FA_SYM=0` caller PCs are shifted by 8 bits (`FA_PC_SHIFT=8`) into 256 B buckets instead. A 2 KiB TLS lookaside cache prevents mid-tick lookups from polluting L2/L3.
6. **Compact 32-Byte `PageMeta` + Geometric Slabs + Next-Fit + Recycle Hysteresis:**
   `PageMeta` is packed into exactly `32 bytes`. Dedicated arenas grow slabs geometrically from `64 KiB` up to `2 MiB` (`64 KiB` base quantum), always allocating from the lowest physical slab address (exact binary min-heap) and lowest free bitmap bit (`_BitScanForward64` / `__builtin_ctzll`) when switching slabs, while next-fit (`FA_NEXT_FIT=1`) keeps filling the previous slab in slot order so co-created objects stay adjacent. Large transient slabs are recycled immediately when emptied, while single-slab recycle hysteresis (`FA_RECYCLE_HYST=1`) retains the initial slab of tiny `0→1→0` scratch arenas so per-tick pathfinding/signal allocators never thrash `pool_lock`. Freed pages stay in the pool for reuse. When half of the used memory and at least `256 MiB` became free, for example after a map was closed, idle `2 MiB` ranges of `4 KiB` pages go back to Windows (`FA_TRIM=1`). `1 GiB` and `2 MiB` large pages stay until the process exits.
7. **Lock-Free Worker TLS Magazine + 64B / Odd-64B Coloring:**
   Worker threads (`!tls_is_main`) get a lock-free `64 × 16` per-arena TLS magazine (`FA_WTLS=1`, flushed automatically in `DllMain(DLL_THREAD_DETACH)`) for allocations `<= 8,256 B`, eliminating cross-core `Arena` spinlock bouncing during multi-threaded Factorio 2.0 ticks. All size classes `>= 240 B` are 64-byte aligned (`FA_ALIGN64=1`), classes `>= 512 B` use odd multiples of 64 bytes (`FA_ODD64=1`), and even-64B / small (`<= 160 B`) `>= 512 KiB` slabs reserve `4 KiB` of coloring slack (`FA_COLOR_KB=4`, `FA_EVEN_COLOR=1`) to stagger slab bases across all 64 L1d sets.

## Control Behavior Prefetching (`FA_CB_OPT`)

This optional accelerator replaces `ControlBehaviorManager::update` of Factorio 2.x with a batched, three-stage AMAC (Asynchronous Memory Access Chaining) prefetch pipeline. It is off by default, and its effect has not been measured on Windows yet.

No PDB and no fixed addresses are needed. The class is found by its C++ type information (RTTI), and the machine code of its update function is decoded to recover the field offsets and the virtual-table index. Only the entry in the virtual table is replaced, the code of the game stays as it is. The function must also do nothing besides the behavior updates and the finish calls, so a game version that adds other work to it is not replaced. An unknown version keeps the function of the game. Factorio 1.1 has no such class.

- **Batching.** Each worker claims up to `FA_CB_BATCH` behaviors (64 by default) at a time with an atomic increment, reducing contention on the shared index. The original finish routine runs for each claim, and the order of behaviors within a claim stays the same.
- **Stage 0 (`D1=16`).** Prefetches the behavior at that lookahead distance into the cache.
- **Stage 1 (`D2=10`).** Reads the behavior's vtable, takes the distance to the start of the object from the type information and prefetches its body. The worker reuses the last lookup across adjacent behaviors and keeps a 128-entry thread-local vtable cache.
- **Stage 2 (`D3=4`).** Prefetches the connected red and green wire networks for behaviors whose wire layout was decoded.

| `FA_CB_OPT` | Behavior |
| :---: | :--- |
| `0` | Original Factorio worker (default). |
| `1` | Batched prefetching, using temporal `PREFETCHT0` hints for the behavior body. |
| `2` | Batched prefetching, using non-temporal `PREFETCHNTA` body reads and temporal pointer and network hints. |
| `3` | Batching alone, a baseline for measuring the effect of prefetching. |

Mode 2 can also replace the last body read hint with a write hint (`PREFETCHW`) at the state of the behavior, which the update writes. This needs a CPU with PRFCHW and a decoded state offset between `0x1c0` and `0x1ff`, at least 64 bytes behind the wire fields. Otherwise the read hint is used. `FA_CB_PREFETCHW=0` disables the write hint.

The lookaheads are ordered `D1 >= D2 >= D3`, other values are clamped. Batches with at most `D1` behaviors skip the pipeline.

## Prerequisites: Huge & Large Pages (`SeLockMemoryPrivilege`, Recommended)

Without this privilege, `factorio_alloc_windows` automatically falls back to standard `4 KiB` demand-committed pages (still providing call-site arena isolation, 64B/odd-64B anti-aliasing, and lock-free worker TLS). Enabling `SeLockMemoryPrivilege` unlocks **true `1 GiB` Huge Pages** (and `2 MiB` Large Pages), which delivers the largest TLB speedup.

### Windows 10 / 11 Pro & Enterprise (`secpol.msc`)

1. Press `Win+R`, run `secpol.msc` (or `gpedit.msc`).
2. Navigate to **Local Policies → User Rights Assignment → Lock pages in memory**.
3. Add your Windows user account, click **OK**, and **sign out or reboot**.

### Windows 10 / 11 Home (Built-In `secedit` — No Third-Party Tools Needed)

Windows Home uses the same kernel as Pro and **fully supports `1 GiB` / `2 MiB` large pages**—it only lacks the `secpol.msc` GUI. You can grant `SeLockMemoryPrivilege` using the built-in `secedit` command from an **Administrator Command Prompt**:

1. Find your account SID:
   ```cmd
   whoami /user
   ```
   Copy the `S-1-5-21-...` value shown next to your username.
2. Export the current security policy:
   ```cmd
   secedit /export /cfg "%TEMP%\secpol.cfg"
   ```
3. Open `%TEMP%\secpol.cfg` in Notepad (`notepad "%TEMP%\secpol.cfg"`), find the `[Privilege Rights]` section, and add (or append to) the `SeLockMemoryPrivilege` line using your SID prefixed with `*`:
   ```ini
   [Privilege Rights]
   SeLockMemoryPrivilege = *S-1-5-21-YOUR-SID-HERE
   ```
   *(If a `SeLockMemoryPrivilege = ...` line already exists, append `,*S-1-5-21-YOUR-SID-HERE` to the end of it.)*
4. Import the updated policy and clean up the temporary files:
   ```cmd
   secedit /configure /db "%TEMP%\secpol.sdb" /cfg "%TEMP%\secpol.cfg" /areas USER_RIGHTS
   del "%TEMP%\secpol.cfg" "%TEMP%\secpol.sdb"
   ```
5. **Sign out or reboot** for the new privilege to take effect.

### Verifying Huge Pages Are Active

* Run `whoami /priv` in Command Prompt/PowerShell — `SeLockMemoryPrivilege` should appear in the list (it shows as `Disabled` until a process requests it, which `factorio_alloc_windows` enables automatically at startup).
* Run Factorio once with `FA_STATS=1`; the exit summary should report `1GiB HugePages: X.XX GiB` instead of `4KiB committed`.

## Building (Windows x64)

Requires only the Windows SDK / MSVC or MinGW-w64 (links only `kernel32.dll`):

### Drop-In `version.dll` Proxy (Recommended — No Injector Required)
* **MSVC** (x64 Native Tools Command Prompt for VS):
  ```bat
  cl /O2 /GL /MT /LD /DFA_PROXY_VERSION factorio_alloc_windows.c /Fe:version.dll
  ```
* **MinGW-w64** (MSYS2 UCRT64 / MINGW64):
  ```bash
  x86_64-w64-mingw32-gcc -O3 -march=native -Wall -Wextra -shared -DFA_PROXY_VERSION factorio_alloc_windows.c -o version.dll
  ```

### Standalone Injectable DLL
Omit `-DFA_PROXY_VERSION`:
```bat
cl /O2 /GL /MT /LD factorio_alloc_windows.c /Fe:factorio_alloc.dll
```

### Make
With MinGW-w64 and GNU Make one command builds both libraries, in an MSYS2 shell on Windows or on Linux:
```bash
make            # version.dll and factorio_alloc.dll, optimized for the build machine
make portable   # the same in portable/, targeting x86-64-v3
```
The native build uses `-march=native`. For another CPU, use the portable build or set `PORTABLE_ARCH` to a compatible architecture (for example `x86-64`).

### Tests
`make test` builds the test suite and runs it in about half a minute. See [tests/README.md](tests/README.md) for the requirements, MSVC and additional suites.

### Source Layout
The source modules in `src/` are compiled through `factorio_alloc_windows.c`, so every command above names only this file. A module with the same name as in the Linux project holds the same parts. Only the Windows version has `fa_compiler.h` for the differences between the compilers, `fa_hooks.c` for the import table hooks and `fa_dll.c` for the exports of the DLL.

## Usage

### Standalone / Steam Factorio
1. Copy `version.dll` into your Factorio binary directory next to `factorio.exe` (e.g. `...\Factorio\bin\x64\version.dll`, or `...\SteamApps\common\Factorio\bin\x64\version.dll`).
2. Launch Factorio normally (no Steam launch options required).
3. To uninstall or revert to the stock Windows heap, delete or rename `version.dll` from `Factorio\bin\x64\`.

### Benchmark Mode
```powershell
$env:FA_STATS = "1"
.\factorio.exe --benchmark save.zip --benchmark-ticks 1000 --benchmark-runs 3
```

## Environment Variables

All optimal settings are enabled by default. You can override them at runtime for tuning or profiling:

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` *(auto)* | Target budget (in GiB, `1`–`128`) of `1 GiB` Huge / `2 MiB` Large Page backing. `0` auto-sizes from available RAM (leaving ≥4 GiB headroom, capped at 60% RAM / 16 GiB) inside a 128 GiB virtual window with seamless `4 KiB` demand-commit overflow; `-1` disables huge/large pages. |
| `FA_LAZY` | `1` | Materialize `1 GiB` huge/large page slices lazily on demand (`1`) vs. locking `FA_POOL_GB` upfront in `DllMain` (`0`). |
| `FA_STATS` | `0` | Set to `1` to print `1 GiB`/`2 MiB`/`4 KiB` backing, `meta` usage, `wrap-misses`, and the top 25 arenas (with PE RVAs) to `stderr` and `OutputDebugStringA` on exit. `2` shows up to 128 arenas with a peak of at least four pool pages. |
| `FA_UNWRAP` | `1` | Unwrap statically linked CRT/C++ frames (`HeapAlloc` ← `_malloc_base` ← `malloc` ← `operator new`) via `.pdata` (`0` disables). |
| `FA_PROMOTE` | `32` | Allocations before a `(size_class, caller_pc)` site promotes from nursery to a dedicated arena (`0` disables). |
| `FA_SYM` | `1` | Group promoted allocations by the function around the call and size class (`0` uses caller PC buckets). |
| `FA_PC_SHIFT` | `8` | Right-shift caller PC by `N` bits (`8` = 256 B bucket) when `FA_SYM=0` or the executable has no exception directory. |
| `FA_TRIM` | `1` | Give idle `4 KiB` pages back to Windows when half of the used memory became free (`0` keeps them for reuse). |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth for dedicated arenas: `0` = fixed `64K`/`256K`, `1` = up to `1 MiB`, `2` = up to `2 MiB`. |
| `FA_FULL_RECYCLE` | `1` | Reclaim 100%-emptied dedicated slabs down to 0 (`1`) vs. keeping 1 cached slab (`0`). |
| `FA_RECYCLE_HYST` | `1` | Retain the single initial slab of tiny scratch arenas (`peak_pages <= min_slab_pages`) so `0→1→0` scratch sites never thrash `pool_lock`. |
| `FA_WTLS` | `1` | Lock-free `64 × 16` per-arena TLS magazine on worker threads only (`!tls_is_main`, up to `8256 B`). |
| `FA_ALIGN64` | `1` | 64-byte cache-line align all size classes `>= 240 B` (`2` aligns `>= 192 B`, `0` disables). |
| `FA_ODD64` | `1` | Odd-64B stride anti-aliasing for all classes `>= 512 B` (`2` extends to `>= 256 B`, `0` power-of-2 only). |
| `FA_COLOR` | `1` | Odd-64B stride coloring on power-of-2 size classes (`512 B` – `32 KiB`). `FA_ODD64` covers the same classes, so this only matters with `FA_ODD64=0`. |
| `FA_SLACK_COLOR` | `1` | Zero-cost 64-byte base offset staggering inside natural slab/span tail slack. |
| `FA_COLOR_KB` | `4` | Reserved L1d coloring slack in KiB (`0`–`60`) on `>= 512 KiB` slabs. |
| `FA_EVEN_COLOR` | `1` | Apply `FA_COLOR_KB` only to even-64B and `<= 160 B` classes so odd-64B classes stay tightly packed. |
| `FA_A48` | `0` | Up-align `33..48 B` allocations to `64 B` (`0` = dense `48 B` slots, `1` = `64 B`). |
| `FA_A600` | `1` | Up-align `577..608 B` allocations (`640 B` when `FA_ODD64=0`, `704 B` when `FA_ODD64=1`). `0` uses `608 B` slots. |
| `FA_ALLOW_8B` | `0` | Pack `1..8 B` allocations into `8 B` slots (`0` uses 16-byte-aligned `16 B` slots to match Win64 ABI). |
| `FA_TIGHT` | `0` | Use uncolored tight slots for `2120 B` (`2128 B`) and `4640 B` (`4640 B`). |
| `FA_NEXT_FIT` | `1` | Keep allocating from the slab of the previous allocation, continuing after its slot (`0` restarts from the lowest slab and lowest free slot every time). |
| `FA_CB_OPT` | `0` | Control behavior worker mode (`0`–`3`, see above). |
| `FA_CB_PREFETCHW` | `1` | Enable the state write hint of mode 2 when supported. |
| `FA_CB_BATCH` | `64` | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1`, `FA_CB_D2`, `FA_CB_D3` | `16`, `10`, `4` | Lookahead distances of the three stages in behaviors. |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` set for child processes (`0` clears `FA_STATS` after init so child tools stay quiet). |
| `FA_FORCE_INIT` | `0` | Set to `1` to force full 128 GiB pool initialization and IAT hooking even for non-`factorio*` process names. |

### Diagnostics

The report of `FA_STATS=1` also shows which settings are in effect:

- `sym=1(102604 entries)` for function grouping and the number of entries in the exception directory.
- `cb=2(b=64,16/10/4,on=1)` for the control behavior mode, batch and distances, and whether the worker was installed.
- `cbw=1(state=0x1e0)` when the state write hint is active, with the decoded byte offset.
- `cbm:beg=0x10,...` with the decoded layout, or `cbm:off` when the update function was not found.

### Differences From the Linux Version

- `FA_HUGE_TEXT` does not exist. Windows cannot move parts of a loaded executable into large pages.
- `FA_INHERIT` does not exist, there is no `LD_PRELOAD` that child processes could inherit.
- The Linux game calls `malloc_trim` to give memory back, the Windows game has no such call. `FA_TRIM` does it on its own instead.

## Factorio 2.0 / 2.1 Space Age Notes

* The core engine—unified `128 GiB` pool with lazy `1 GiB` Huge Page slicing, portable `.pdata` unwrapper, nursery-to-dedicated promotion, geometric slabs, next-fit placement, worker TLS magazine, and tail-slack coloring—is version-independent and works directly on Factorio 2.0/2.1 Space Age.
* Because `FA_LAZY=1` is enabled by default, `factorio_alloc_windows` only locks the exact `1 GiB` slices your save actually touches (e.g., `5.00 GiB` for `fse.zip`, `8.00 GiB` for `dmb_main_research_prod.zip`) with zero startup stall. On very large multi-planet Space Age saves exceeding `16 GiB`, set `FA_POOL_GB` higher (up to `128`) or let overflow spill seamlessly into `4 KiB` demand-committed pages.
