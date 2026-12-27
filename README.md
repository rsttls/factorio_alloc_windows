# factorio_alloc_windows

A standalone Windows x64 memory allocator and performance optimization library for Factorio, designed to improve UPS (updates per second) without modifying the game itself on disk or requiring any changes to your saves or mods.

The project focuses on improving CPU cache locality, reducing memory translation overhead, and optimizing memory access patterns during simulation. It is particularly aimed at large factories, megabases, and complex modpacks such as Space Exploration, Space Age, Krastorio 2, and Pyanodons.

This project was developed with extensive AI assistance, including Gemini, Claude and ChatGPT.

This repository contains the Windows x64 port of the [Linux implementation](https://github.com/rsttls/factorio_alloc), delivered as a drop-in `version.dll` proxy with no injector or third-party hooking library required.

This experimental branch targets **Factorio 2.1.28 win64** for the additional optimizations. To enable the preset after [installing the proxy](#installing-standalone--steam), run the following in PowerShell from the game’s `bin\x64` directory.

```powershell
$env:FA_ALL_OPT = "1"
.\factorio.exe
```

## Features

- Unified 128 GiB contiguous virtual pool with lazy 1 GiB Huge Pages (`VirtualAlloc2` placeholders) and automatic 2 MiB Large Page / 4 KiB fallback.
- Portable `.pdata` `UNWIND_INFO` call-site unwrapper and enclosing-function grouping (`FA_SYM=1`, no PDB required).
- Automatic PE IAT hooking for both static `/MT` (`HeapAlloc`/`HeapReAlloc`/`HeapFree`/`HeapSize`) and dynamic `/MD` (`ucrtbase`) builds, plus a drop-in `version.dll` proxy.
- Compact 32-byte `PageMeta`, geometric slabs, next-fit placement, worker thread-local magazines, and 64B/odd-64B cache-line coloring.
- Automatic returning of idle 2 MiB chunks of 4 KiB pages back to Windows (`FA_TRIM=1`).
- Optional batched prefetching for Factorio 2.x control network behaviors (`FA_CB_OPT`).
- Optional energy, entity and radar updates for Factorio 2.1.28. No third-party allocator or hook library is required.

**Performance gains depend on your CPU, save, game version, and configuration.**

## Performance

For detailed benchmark results across Factorio 1.1, 2.0, and 2.1, see the Linux repository benchmarks:
**[factorio_alloc/docs/BENCHMARKS.md](https://github.com/rsttls/factorio_alloc/blob/main/docs/BENCHMARKS.md)**.

Windows benchmarks for the latest port have not been measured because no Windows systems are available for testing.

## Compatibility

The core allocator targets 64-bit Windows (Windows 10 1803+ / Windows 11 recommended for `VirtualAlloc2` huge-page placeholders) and Factorio 1.1, 2.0, and 2.1. Building requires MSVC (x64 Native Tools) or MinGW-w64. Control behavior optimization (`FA_CB_OPT`) targets Factorio 2.x.

## Stability

The allocator runs by default. All game-specific optimizations are opt-in.

- **Core allocator (default):** Drop-in `version.dll` proxy / IAT hook with no modification of Factorio's code on disk. It skips initialization for non-`factorio*` processes unless `FA_FORCE_INIT=1`, and forwards pre-hook and private-heap pointers back to Windows.
- **Optional feature (`FA_CB_OPT`):** Disabled by default. It discovers `ControlBehaviorManager::update` via RTTI, validates the decoded layout and runs the original function in an interpreter on synthetic lists before replacing its vtable entry. If anything does not match, Factorio's native update function remains active and a warning is printed to `stderr`.
- **Energy, entity and radar updates** replace selected instructions in memory at startup. Use the `version.dll` proxy so these changes finish before simulation starts. Each group checks its expected layout and prepares all patch sites before writing. A group can remain inactive if the executable or CPU is unsupported. See [configuration](docs/CONFIGURATION.md#optional-features) for diagnostic settings.

This is still experimental software. Test on a copy of your save and compare simulation checksums and UPS before adopting it for long-term play.

## Quick start

### Building

See [building and testing](docs/BUILDING.md) for MSVC, MinGW-w64, and `make` instructions. With MinGW-w64 and GNU Make:

```bash
git clone --branch 2.1.28-experimental https://github.com/rsttls/factorio_alloc_windows.git
cd factorio_alloc_windows
make
```

This produces `version.dll` (drop-in proxy) and `factorio_alloc.dll` (standalone injectable DLL).

### Installing (Standalone / Steam)

1. Copy `version.dll` into your Factorio binary directory next to `factorio.exe` (for example, `...\Factorio\bin\x64\version.dll` or `...\SteamApps\common\Factorio\bin\x64\version.dll`).
2. Launch Factorio normally (no Steam launch options or injector required).

### Removing

Delete or rename `version.dll` from `Factorio\bin\x64\`. No changes to your saves or mods are necessary.

## Huge pages

Without special privileges, `factorio_alloc_windows` automatically falls back to standard 4 KiB demand-committed pages (still providing call-site arena isolation, coloring, and worker TLS magazines). Granting `SeLockMemoryPrivilege` unlocks true 1 GiB Huge Pages and 2 MiB Large Pages.

See [huge-page configuration](docs/HUGE_PAGES.md) for Windows Pro/Enterprise (`secpol.msc`) and Home (`secedit`) setup instructions and verification steps.

## Optional optimizations

- `FA_ALL_OPT=1`: convenience flag that enables the full recommended Factorio 2.1.28 optimization stack (`FA_CB_OPT=2`, `FA_EN_OPT=1`, `FA_EOL_OPT=2`, `FA_EN_SPARSE=1`, `FA_RADAR_OPT=1`, `FA_EN_WINDOW=1`, `FA_RADAR_SCAN=4`). Individual environment variables override the defaults set by `FA_ALL_OPT`.
- `FA_CB_OPT`: batches Factorio 2.x control behavior updates (`1` temporal prefetching, `2` non-temporal body prefetching, `3` batching only). Primarily benefits circuit- and combinator-heavy factories. Disabled by default (`0`).
- `FA_EN_OPT`: bit-identical AVX2 `ElectricSourceGroup::getDemand` & `useDemand` detours (`1` prefetch, `2` zero-skip + prefetch, `3` zero-skip only). Requires AVX2. Disabled by default (`0`).
- `FA_EN_SPARSE`: sparse full-power energy replay scoped to `ElectricNetworkManager::update` (`1` replay with prefetch, `2` diagnostic, `3` replay without prefetch; `FA_EN_SPARSE_THRESH`, default `25`). Disabled by default (`0`).
- `FA_EN_WINDOW`: network-scoped parallel `getDemand` window using Win32 worker threads + `RtlWaitOnAddress` (`1` 2-way LPT, `2` observe order only, `3` 2-way with serial verification, `4`/`5` 3-way/4-way LPT; `FA_EN_WINDOW_MIN`, default `4096`). Disabled by default (`0`).
- `FA_EOL_OPT`: synchronous main-thread AMAC inner-loop prefetch bridges for the 8 hot entity lists (`1` 6-list, `2` 8-list, `3` 8-list deep; `FA_EOL_MASK` bitmask override). Disabled by default (`0`).
- `FA_RADAR_OPT`: BMI2 `PDEP` replacement for `Util::mortonIndex` (`1` 47 B in-place stub, `2` diagnostic verifier, `3` detour). Requires BMI2. Disabled by default (`0`).
- `FA_RADAR_SCAN`: `Radar::scanSector` sector search geometry optimization (`1` ordered axes, `2` shadow verifier, `3` ordered+prefetch, `4` columns-first recommended, `5` columns-first+prefetch). Requires BMI2. Disabled by default (`0`).

Recommended starting points when testing `FA_CB_OPT`:

| CPU | Optional setting |
| :--- | :--- |
| AMD | `FA_CB_OPT=2` |
| Intel | `FA_CB_OPT=1` |

Its effect has not been measured on Windows yet. Actual performance depends on your processor and save; benchmark both modes to find the best configuration for your workload.

See the [configuration reference](docs/CONFIGURATION.md) for all settings.

## Documentation

- [Huge-page configuration](docs/HUGE_PAGES.md) — granting `SeLockMemoryPrivilege` on Windows Pro/Home and verifying 1 GiB / 2 MiB pages.
- [Configuration reference](docs/CONFIGURATION.md) — complete environment variable reference and differences from the Linux version.
- [Technical internals](docs/INTERNALS.md) — allocator architecture, `.pdata` unwrapping, IAT hooking and control behavior optimization.
- [Benchmarks (Linux)](https://github.com/rsttls/factorio_alloc/blob/main/docs/BENCHMARKS.md) — detailed performance results and methodology on Linux.
- [Building and testing](docs/BUILDING.md) — MSVC, MinGW-w64, portable builds, source layout and test suites.
- [Troubleshooting](docs/TROUBLESHOOTING.md) — compatibility, `FA_STATS=1` diagnostics and common issues.

## License

[MIT](LICENSE)
