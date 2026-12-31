# factorio_alloc_windows

> **Use this branch only with Factorio 2.1.28 on x86-64 Windows.** For other versions, use [main](https://github.com/rsttls/factorio_alloc_windows/tree/main).
>
> **`FA_ALL_OPT=1` is the Windows default.** Install `version.dll` next to `factorio.exe` and launch normally. This branch shares the core allocator with `main` and adds optimizations for circuits, electric networks, entity updates, radar, charts and asteroid collectors. Set `FA_ALL_OPT=0` for the allocator alone, with individual feature overrides unset.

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

The following measurements are from **Linux only**. Windows performance has not been measured. Across four saves, the full optimizations improved UPS over an optimized Linux `main` configuration by **7.73% on Intel** and **9.98% on AMD** (geometric means).

These results come from [Experiment 23](https://github.com/rsttls/factorio_alloc/blob/4512ed20252239ec5fc6e8b5156cb14baecc18a7/EXPERIMENTS.md?plain=1#L612) on experimental snapshot `b29e9e677787`. Each configuration ran twice for 2,000 ticks per save. Simulation checksums matched across all 40 runs for their respective saves.

Both Linux configurations used `FA_HUGE_TEXT=2` and either `FA_CB_OPT=1` on Intel or `FA_CB_OPT=2` on AMD. The full configuration added the electric network, entity update and radar optimizations. These measurements predate the five additional Windows features below. Windows has no `FA_HUGE_TEXT` setting.

### Linux on Intel Core i7-12700KF

| Save | Stock (glibc) UPS | `main` UPS | Full UPS | Full vs `main` | Full vs stock |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `clux-5M-prom-106` | 75.19 | 96.82 | 99.39 | +2.65% | +32.19% |
| `dmb_abucnasty_2026_08_28` | 111.99 | 136.42 | 146.30 | +7.24% | +30.64% |
| `mrx8024-8M-ammo` | 126.26 | 160.41 | 184.63 | +15.09% | +46.23% |
| `mrx8024-8M-prom` | 47.23 | 61.80 | 65.69 | +6.29% | +39.06% |
| **Geometric mean gain** | — | — | — | **+7.73%** | **+36.89%** |

### Linux on AMD Ryzen 5 5500

| Save | `main` UPS | Full UPS | Full vs `main` |
| :--- | ---: | ---: | ---: |
| `clux-5M-prom-106` | 62.27 | 64.16 | +3.04% |
| `dmb_abucnasty_2026_08_28` | 90.14 | 98.43 | +9.20% |
| `mrx8024-8M-ammo` | 102.55 | 125.04 | +21.93% |
| `mrx8024-8M-prom` | 40.42 | 43.11 | +6.64% |
| **Geometric mean gain** | — | — | **+9.98%** |

Experiment 23 included stock Factorio only on Intel. The [earlier Linux allocator benchmarks](https://github.com/rsttls/factorio_alloc/blob/2.1.28/docs/BENCHMARKS.md) compare falloc with glibc and mimalloc on both CPUs.

## Compatibility

This branch targets Factorio 2.1.28 win64 only. Use a DLL built for your CPU. The portable build targets x86-64-v3 by default. Windows 10 version 1803 or newer is recommended for `VirtualAlloc2` placeholders. See [building and testing](docs/BUILDING.md) for MSVC, MinGW-w64 and CPU options.

## Stability

- **Core allocator.** The proxy redirects heap and C runtime imports in memory at startup. It forwards pre-existing allocations and private-heap pointers to Windows.
- **Game optimizations.** The default preset checks the executable layout and CPU support before installing hooks. If a check fails, the affected code stays native. Use `FA_STATS=1` to [check which hooks installed](docs/TROUBLESHOOTING.md#compatibility-and-diagnostics).
- **Testing.** The [Factorio correctness scenario](tests/README.md#factorio-2128-correctness-checks) compares sampled simulation state and radar events against unmodified Windows Factorio under Wine. It does not cover every simulation path.

This is experimental software. Test on a copy of your save before adopting it for long-term play. Remove the proxy before upgrading Factorio.

## Quick start

### Building

With MinGW-w64 and GNU Make, run the following in a Bash shell. If your compiler is named `gcc`, use `make CC=gcc` for the last step.

```bash
git clone --branch 2.1.28 https://github.com/rsttls/factorio_alloc_windows.git
cd factorio_alloc_windows
make
```

This produces `version.dll`, `version_relaxed.dll` and `factorio_alloc.dll`, optimized for the build machine. Use **`version.dll`** (vanilla-exact `FA_ALL_OPT=1`) or **`version_relaxed.dll`** (`FA_ALL_OPT=1` + `FA_RELAXED=1`, rename to `version.dll` before installing).

### Installing (standalone or Steam)

1. Close Factorio and locate its `bin\x64` directory. For Steam, browse the game's installed files.
2. Copy `version.dll` next to `factorio.exe`. If a different proxy already occupies that path, back it up first.
3. Launch Factorio normally. The full preset is on by default, with no Steam launch options or environment variables required.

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

The five new modes require the exact supported 2.1.28 Win64 executable layout (both Standalone and Steam). Check `FA_STATS=1` or `%TEMP%\falloc\latest.log` for `cbsk`, `eolw`, `chart`, `acb` and `acn`. The standard `version.dll` excludes relaxed modes; use `version_relaxed.dll` (renamed to `version.dll`) or `FA_RELAXED=1` to enable `FA_CB_SKIP=1` and `FA_EOL_SORT=7`.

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
