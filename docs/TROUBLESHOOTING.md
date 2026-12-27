# Troubleshooting

[Back to README](../README.md)

## Compatibility and diagnostics

Use this branch only with Factorio 2.1.28 win64. Check that the [proxy](../README.md#quick-start) is named `version.dll`, sits next to `factorio.exe` and was built for the target CPU. Restart the game after changing the proxy or environment variables.

Start a standalone game from `bin\x64` in PowerShell with statistics enabled.

```powershell
$env:FA_STATS = "1"
.\factorio.exe 2> fa-stats.txt
```

After a normal exit, check `fa-stats.txt` for `[FA-WIN]` lines. The DLL sends the same information to `OutputDebugStringA`. The default preset requests seven game optimizations. Check the activation fields to see which ones installed.

| Field | Meaning |
| :--- | :--- |
| `sym=1(... entries)` | Function grouping is requested. A positive entry count means a grouping table is available. |
| `cb=2(b=64,16/10/4,on=1)` | Control behavior mode 2 installed with its default batch size and prefetch distances. |
| `cbw=1` | The state write hint is active. `cbm:beg` starts the decoded layout. |
| `opts: all=1` | The preset is enabled. Individual overrides may change the following modes. |
| `en=1(on=1)` | The shared AVX2 demand hooks installed. The `on` field can be 1 even with `FA_EN_OPT=0`. |
| `ensp=1(on=1,th=25)` | Sparse replay installed with a 25% threshold. |
| `enw=1(on=1,min=4096)` | Parallel demand is active with the default source threshold. |
| `eol=2(n=8)` | All eight selected entity loops installed. |
| `radar=1(on=1)` and `rscan=4(on=1)` | Both BMI2 radar hooks installed. |

### A hook stays off

Check for inherited `FA_*` overrides and startup warnings. Energy needs AVX2 and radar needs BMI2. The DLL also checks executable layout, including PE exception data and decoded instructions. A failed check leaves the affected code native. No PDB is required. `FA_SYM=0` disables grouping by function while leaving game hook discovery enabled.

A control behavior warning or `cbm:off` means the allocator could not validate the update function. Factorio keeps its original worker. This warning can appear even without statistics.

### Verifying energy updates

Set `FA_STATS=2` and look for `sp: rep` (groups replayed) and `enw: disp` (parallel dispatches). A small network may use neither path. For a diagnostic run, `FA_EN_SPARSE=2` compares the recorded changes with the current buffers and performs a dense update. `FA_EN_WINDOW=3` compares parallel calculations with a serial rerun. In each relevant section look for a positive `checked` count and `mismatch=0`.

If checks disagree, disable all three energy settings as described in [configuration](CONFIGURATION.md#optional-features) and compare the same input with unmodified Factorio.

## Huge pages

The exit report lists 1 GiB, 2 MiB and 4 KiB backing together. A nonzero `4KiB committed` value can coexist with large pages. If both large page counts are zero, check `FA_POOL_GB`, available memory and `whoami /priv`. See [huge-page configuration](HUGE_PAGES.md) for setup and verification.

## Reporting issues

Try the same input with `FA_ALL_OPT=0` and no individual feature overrides, then again with the proxy removed. Include the Factorio build, CPU, Windows version, compiler flags, `FA_*` environment settings, relevant statistics and a reproducible example. Mention Wine and its version if applicable.
