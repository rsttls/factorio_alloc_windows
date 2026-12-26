# Troubleshooting

[Back to README](../README.md)

## Compatibility and diagnostics

The core allocator targets Windows x64 Factorio 1.1, 2.0, and 2.1. `FA_CB_OPT` uses runtime RTTI discovery, instruction decoding, and interpreter verification, and does not rely on fixed Factorio function addresses.

Set `FA_STATS=1` to check 1 GiB / 2 MiB / 4 KiB backing, `meta` usage, `wrap-misses`, peak live pages, high-water usage, top arenas (with PE RVAs), and effective feature flags. The report is written to both `stderr` and `OutputDebugStringA` on exit and includes:

- `sym=1(102604 entries)` for function grouping and the number of entries in the exception directory.
- `cb=2(b=64,16/10/4,on=1)` for the control behavior mode, batch and distances, and whether the worker was installed.
- `cbw=1(state=0x1e0)` when the state write hint is active, with the decoded byte offset.
- `cbm:beg=0x10,...` with the decoded layout, or `cbm:off` when the update function was not found.

## `FA_CB_OPT` warning at startup

If `FA_CB_OPT` is enabled and the program's update function is not supported (for example, Factorio 1.1 or a changed 2.x build), the allocator keeps Factorio's native function and prints:

```text
[FA-WIN] warn: FA_CB_OPT has no effect, the update function of this program is not supported
```

This warning is shown even without `FA_STATS=1`.

## Huge pages not active

If `FA_STATS=1` reports `4KiB committed` instead of `1GiB HugePages`:

- Check `whoami /priv` for `SeLockMemoryPrivilege` (it appears as `Disabled` until a process enables it).
- Make sure you signed out or rebooted after granting the privilege.
- See [huge-page configuration](HUGE_PAGES.md) for Pro/Enterprise and Home setup steps.

## Reporting issues

Include the Factorio version, CPU, Windows version/build, compiler/build flags, enabled `FA_*` environment variables, relevant `FA_STATS=1` output, and a reproducible example if possible. Test whether the issue also occurs without `version.dll`.
