# factorio_alloc_windows

> **Use this branch only with Factorio 2.1.28 on x86-64 Windows.** For other versions, use [main](https://github.com/rsttls/factorio_alloc_windows/tree/main).
>
> **`FA_ALL_OPT=1` is the Windows default.** Install `version.dll` next to `factorio.exe` and launch normally. This branch shares the core allocator with `main` and adds optimizations for circuits, electric networks, entity updates, crafting, radar, charts, logistics and asteroid collectors. Set `FA_ALL_OPT=0` for the allocator alone, with individual feature overrides unset.

A custom memory allocator and performance optimization library for Factorio, designed to improve UPS (updates per second) without changing the game executable on disk, your saves or your mods.

The project focuses on CPU cache locality and memory access patterns during simulation, particularly in large factories and complex modpacks such as Space Exploration and Space Age.

This project was developed with extensive AI assistance, including Gemini, Claude and ChatGPT.

This repository contains the Windows x64 port of [factorio_alloc for Linux](https://github.com/rsttls/factorio_alloc/tree/2.1.28). The Windows proxy works without an injector or a third-party hooking library.

## Features

- A 128 GiB virtual allocation pool with 1 GiB huge pages, 2 MiB large pages and automatic fallback to 4 KiB pages.
- Allocation grouping by call site, size class and enclosing function using the Windows exception directory (`.pdata`). No PDB is required.
- Slab allocation, cache-line coloring, worker thread caches and automatic trimming of idle memory.
- Batched control behavior updates with ordered skipping of quiet circuits.
- AVX2 electric demand calculations, sparse energy updates and parallel work on eligible networks.
- Main-thread entity and inserter target prefetching, BMI2 radar lookups and batched chart updates.
- Shorter blend calculations and quadratic spline evaluation for Space Age collector arms.

**Performance gains depend on your CPU, save and configuration.**

## Performance

### Windows on AMD Ryzen 7 5800H laptop (`3×1500` ticks)

The unmodified game against `version.dll` with its defaults (`FA_ALL_OPT=1`), built with MSVC from `34deb5c`, on Windows 11 with 40 GB of DDR4-3200. The runs alternated between both, one game at a time on an otherwise idle machine after a warm-up run. `8M-ammo` has 5 runs each because its times varied by 1.6%, the other saves varied by at most 0.6%. All simulation checksums match unmodified Factorio. The allocator had 2 MiB large pages, which need the right to [lock pages in memory](docs/HUGE_PAGES.md), and no 1 GiB pages.

| Save | Unmodified | `FA_ALL_OPT=1` | Windows gain | Linux Intel gain | Linux AMD gain |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `Megabase_600_Nauvis_done` | 72.88 | 116.13 | +59.34% | +53.75% | +55.35% |
| `clux-5M-prom-106` | 45.06 | 60.48 | +34.22% | +41.29% | +40.01% |
| `dmb_abucnasty_2026_08_28` | 67.45 | 100.70 | +49.29% | +45.27% | +54.10% |
| `mrx8024-8M-ammo` | 71.91 | 127.95 | +77.92% | +72.55% | +89.25% |
| `mrx8024-8M-prom` | 29.22 | 41.25 | +41.17% | +49.70% | +45.64% |
| **Geomean** | — | — | **+51.64%** | **+52.14%** | **+56.00%** |

The Linux columns are the Exp 44 results below. They are not like for like: other CPUs, another default allocator to compare with, `FA_HUGE_TEXT`, and an older preset without the crafting, hub and inventory features of this one.

Without large pages (`FA_POOL_GB=-1`, what users without that right get), the gain is +45.03% on `Megabase_600_Nauvis_done`, +25.49% on `clux-5M-prom-106` and +40.07% on `dmb_abucnasty_2026_08_28`: **+36.61%** on average, compared with +47.25% on the same three saves with large pages.

### Linux

The following measurements are from Linux (`2×1500` ticks across 5 saves, Exp 44, after the `src/fa_en.c` `fp-contract=off` fix). Windows has no `FA_HUGE_TEXT` setting, which is included in Linux `FA_ALL_OPT=1`.

On Linux, `FA_ALL_OPT=1` improves UPS over stock `glibc` by **+52.14% on Intel** and **+56.00% on AMD** (**+28.91%** and **+31.40%** over `mimalloc` with 1 GiB huge pages); adding `FA_RELAXED=1` reaches **+56.05% on Intel** and **+57.77% on AMD** (**+32.23%** and **+32.90%** over `mimalloc`).

`mimalloc` was run with `MIMALLOC_PURGE_DELAY=-1 MIMALLOC_ALLOW_THP=1 MIMALLOC_ALLOW_LARGE_OS_PAGES=1` (`18 GiB` huge pages on Intel, `4 GiB` huge pages on AMD). All 5 saves match vanilla `glibc` simulation checksums exactly under `mimalloc`, `falloc`, and `FA_ALL_OPT=1` (`Intel == AMD`). `FA_RELAXED=1` is intentionally self-deterministic (`Intel == AMD`, 20/20 runs) across all 5 saves.

See the Linux [EXPERIMENTS.md](https://github.com/rsttls/factorio_alloc/blob/2.1.28-experiemental/EXPERIMENTS.md) for the complete experiment log and checksum table.

### Linux on Intel Core i7-12700KF (`2×1500` ticks)

| Save | `glibc` | `mimalloc` (18G HP) | `falloc` | `FA_ALL_OPT=1` | `ALL_OPT + RELAXED` | `ALL_OPT` vs `glibc` / `mimalloc` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| `Megabase_600_Nauvis_done` | 121.54 | 141.17 | 145.88 | 186.86 | 191.44 | +53.75% / +32.36% |
| `clux-5M-prom-106` | 75.13 | 91.78 | 94.99 | 106.14 | 108.17 | +41.29% / +15.65% |
| `dmb_abucnasty_2026_08_28` | 111.37 | 124.67 | 130.08 | 161.79 | 169.08 | +45.27% / +29.77% |
| `mrx8024-8M-ammo` | 125.25 | 147.63 | 152.56 | 216.12 | 220.97 | +72.55% / +46.39% |
| `mrx8024-8M-prom` | 47.44 | 58.00 | 60.86 | 71.01 | 72.28 | +49.70% / +22.42% |
| **Geomean vs `glibc`** | — | **+18.01%** | **+22.60%** | **+52.14%** | **+56.05%** | — |
| **Geomean vs `mimalloc`** | — | — | **+3.88%** | **+28.91%** | **+32.23%** | — |

### Linux on AMD Ryzen 5 5500 (`2×1500` ticks)

| Save | `glibc` | `mimalloc` (4G HP) | `falloc` | `FA_ALL_OPT=1` | `ALL_OPT + RELAXED` | `ALL_OPT` vs `glibc` / `mimalloc` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| `Megabase_600_Nauvis_done` | 77.45 | 90.50 | 95.12 | 120.32 | 121.89 | +55.35% / +32.95% |
| `clux-5M-prom-106` | 48.93 | 58.64 | 61.05 | 68.50 | 69.38 | +40.01% / +16.82% |
| `dmb_abucnasty_2026_08_28` | 71.24 | 81.91 | 86.40 | 109.78 | 112.18 | +54.10% / +34.03% |
| `mrx8024-8M-ammo` | 76.59 | 93.65 | 98.85 | 144.95 | 144.46 | +89.25% / +54.79% |
| `mrx8024-8M-prom` | 31.69 | 37.97 | 39.74 | 46.16 | 46.75 | +45.64% / +21.58% |
| **Geomean vs `glibc`** | — | **+18.72%** | **+24.63%** | **+56.00%** | **+57.77%** | — |
| **Geomean vs `mimalloc`** | — | — | **+4.98%** | **+31.40%** | **+32.90%** | — |

## Compatibility

This branch targets Factorio 2.1.28 win64 only. Use a DLL built for your CPU. The portable build targets x86-64-v3 by default. Windows 10 version 1803 or newer is recommended for `VirtualAlloc2` placeholders. See [building and testing](docs/BUILDING.md) for MSVC, MinGW-w64 and CPU options.

## Stability

- **Core allocator.** The proxy redirects heap and C runtime imports in memory at startup. It forwards pre-existing allocations and private-heap pointers to Windows.
- **Game optimizations.** The default preset checks the executable layout and CPU support before installing hooks. If a check fails, the affected code stays native. Use `FA_STATS=1` to [check which hooks installed](docs/TROUBLESHOOTING.md#compatibility-and-diagnostics).
- **Testing.** The [Factorio correctness scenario](tests/README.md#factorio-2128-correctness-checks) compares sampled simulation state and radar events against unmodified Windows Factorio under Wine. It does not cover every simulation path.

This is experimental software. Test on a copy of your save before adopting it for long-term play. Remove the proxy before upgrading Factorio.

## Quick start

Two proxy DLL variants are provided:

- **`version.dll`** — enables `FA_ALL_OPT=1` by default and preserves vanilla Factorio determinism (simulation checksums match unmodded Factorio).
- **`version_relaxed.dll`** — enables `FA_ALL_OPT=1` and `FA_RELAXED=1` by default (rename to `version.dll` before installing). The relaxed optimizations change Factorio determinism, so simulation checksums differ from vanilla (still self-deterministic across runs; intended for singleplayer or multiplayer where every peer uses the same relaxed preset, not vanilla multiplayer). See [self-determinism and relaxed optimizations](docs/CONFIGURATION.md#self-determinism-and-relaxed-optimizations).

### Building

With MinGW-w64 and GNU Make, run the following in a Bash shell. If your compiler is named `gcc`, use `make CC=gcc` for the last step.

```bash
git clone --branch 2.1.28 https://github.com/rsttls/factorio_alloc_windows.git
cd factorio_alloc_windows
make
```

This produces `version.dll`, `version_relaxed.dll` and `factorio_alloc.dll`, optimized for the build machine.

### Installing (standalone or Steam)

1. Close Factorio and locate its `bin\x64` directory. For Steam, browse the game's installed files.
2. Copy `version.dll` next to `factorio.exe` (or copy `version_relaxed.dll` and rename it to `version.dll`). If a different proxy already occupies that path, back it up first.
3. Launch Factorio normally. The selected preset (`FA_ALL_OPT=1`, or `FA_ALL_OPT=1` + `FA_RELAXED=1` for `version_relaxed.dll`) is on by default, with no Steam launch options or environment variables required.

### Running with the allocator alone

For a standalone launch from `bin\x64`, open a fresh PowerShell session with no individual feature overrides and run the following.

```powershell
$env:FA_ALL_OPT = "0"
.\factorio.exe
```

Remove the override with `Remove-Item Env:FA_ALL_OPT` or close that shell to restore the default for subsequent launches. For Steam, exit the Steam client completely and start it from the same shell after setting the variable. Launch Factorio from that client. Restart Steam without the override to restore the default.

See [configuration](docs/CONFIGURATION.md#recommended-settings) to disable a single feature.

### Removing the proxy

Close Factorio and remove the allocator's `version.dll` from `bin\x64`. Restore any proxy you backed up. Saves and mods need no changes.

## Huge pages

The allocator works with ordinary 4 KiB pages. Granting **Lock pages in memory** lets Windows try 1 GiB huge pages and 2 MiB large pages. Availability depends on the system and free physical memory. This setting is independent of `FA_ALL_OPT`.

See [huge-page configuration](docs/HUGE_PAGES.md) for setup, sizing and verification.

## Optional optimizations

The Windows preset requests these settings at startup.

- `FA_CB_OPT=2` on AMD and `1` elsewhere batches control behavior updates. `FA_CB_SKIP=3` skips quiet behaviors in their original dispatch order.
- `FA_EN_OPT=1`, `FA_EN_SPARSE=1` and `FA_EN_WINDOW=1` use AVX2 for energy demand, skip unchanged blocks at full power and split eligible work between two threads.
- `FA_EOL_OPT=2` prefetches entities while the main thread walks eight update lists. `FA_EOL_WIN=4` looks ahead to the pickup or drop target of each inserter.
- `FA_RADAR_OPT=1` and `FA_RADAR_SCAN=4` use BMI2 for chart lookups and search radar sectors by column.
- `FA_CHART_BATCH=1` handles pending chart requests and removes consecutive clean entries with BMI2.
- `FA_AC_BLEND=2` and `FA_AC_NURBS=1` reduce the work needed to move asteroid collector arms.
- `FA_CB_PREP=1` prepares quiet circuit updates with a bitmap. `FA_EN_LAZY=3` reuses demand for steady, fully powered beacons.
- `FA_EOL_PRED=1` prefetches labs and adds a ninth loop for thrusters. `FA_INS_STACKS=1` skips empty and repeated stacks during inserter searches.
- `FA_CRAFT_FLOW=1`, `FA_CRAFT_ITEMS=1` and `FA_CRAFT_STEP=1` speed up production statistics, ingredient and product checks, and mid-recipe updates.
- `FA_RADAR_QUEUE=1` caches sector candidates in fully charted areas. `FA_AC_SPAWN=1` filters asteroid collectors by range.
- `FA_ORBIT_SLOTS=1` reuses orbital slot counts. `FA_HUB_COUNTS=1` uses maintained hub totals. `FA_TL_SCHEDULE=1` schedules expensive transport groups earlier.
- `FA_PACK_21=3` adjusts allocation strides. `FA_REPACK=2` groups eligible inventory buffers by field and size class.

The new layout-dependent paths require the 2.1.28 Win64 standalone or Steam executable. Use `FA_STATS=2` to see [activation and work counters](docs/TROUBLESHOOTING.md#compatibility-and-diagnostics). The standard `version.dll` excludes relaxed modes; use `version_relaxed.dll` (renamed to `version.dll`) or `FA_RELAXED=1` to enable `FA_CB_SKIP=1` and `FA_EOL_SORT=7`.

Individual variables override either value of `FA_ALL_OPT`. For example, `FA_RADAR_SCAN=0` keeps chart lookup optimization and leaves sector selection to Factorio.

## Documentation

- [Huge-page configuration](docs/HUGE_PAGES.md) covers Windows privileges, memory requirements and page sizes.
- [Configuration reference](docs/CONFIGURATION.md) lists all environment variables and Windows defaults.
- [Technical internals](docs/INTERNALS.md) explains the allocator, proxy and game optimizations.
- [Linux benchmarks](https://github.com/rsttls/factorio_alloc/blob/2.1.28/docs/BENCHMARKS.md) cover earlier allocator comparisons and methodology.
- [Building and testing](docs/BUILDING.md) covers MSVC, MinGW-w64, portable builds and test suites.
- [Troubleshooting](docs/TROUBLESHOOTING.md) explains diagnostic output and common issues.

## License

[MIT](LICENSE)
