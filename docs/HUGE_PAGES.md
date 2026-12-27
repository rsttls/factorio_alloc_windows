# Huge-page configuration

[Back to README](../README.md)

Factorio 2.1.28 win64 can use the default optimization preset with ordinary 4 KiB pages. The allocator tries 1 GiB huge pages and 2 MiB large pages when the account has `SeLockMemoryPrivilege` and the system can provide them. This is independent of `FA_ALL_OPT`.

## Sizing and overflow

The default `FA_POOL_GB=0` automatically sizes the large-page budget using available RAM, leaving 4 GiB of headroom and capping the budget at 60% of installed RAM or 16 GiB, whichever is smaller. A 128 GiB virtual reservation does not require that much physical memory.

With placeholders and `FA_LAZY=1`, the allocator requests backing as the pool grows. Usage beyond the budget can spill into ordinary pages. Set `FA_POOL_GB=-1` to skip both large page sizes. A positive value up to `128` sets an explicit budget in GiB. Allow room for Windows, the GPU and other applications when choosing it.

## Windows 10 / 11 Pro & Enterprise (`secpol.msc`)

1. Press `Win+R`, run `secpol.msc` (or `gpedit.msc`).
2. Navigate to **Local Policies → User Rights Assignment → Lock pages in memory**.
3. Add your Windows user account, click **OK**, and **sign out or reboot**.

## Windows 10 / 11 Home (built-in `secedit`)

If `secpol.msc` is unavailable and `secedit` is installed, use an **Administrator Command Prompt**. Preserve existing assignments when editing the exported policy.

1. Run `whoami` with the user option to find your account SID.
   ```cmd
   whoami /user
   ```
   Copy the `S-1-5-21-...` value shown next to your username.
2. Save the current policy to a temporary file with `secedit`.
   ```cmd
   secedit /export /cfg "%TEMP%\secpol.cfg"
   ```
3. Open `%TEMP%\secpol.cfg` in Notepad (`notepad "%TEMP%\secpol.cfg"`), find the `[Privilege Rights]` section, and add (or append to) the `SeLockMemoryPrivilege` line using your SID prefixed with `*`. The example shows a single assignment.
   ```ini
   [Privilege Rights]
   SeLockMemoryPrivilege = *S-1-5-21-YOUR-SID-HERE
   ```
   *(If a `SeLockMemoryPrivilege = ...` line already exists, append `,*S-1-5-21-YOUR-SID-HERE` to the end of it.)*
4. Apply the updated user rights and remove the temporary files.
   ```cmd
   secedit /configure /db "%TEMP%\secpol.sdb" /cfg "%TEMP%\secpol.cfg" /areas USER_RIGHTS
   del "%TEMP%\secpol.cfg" "%TEMP%\secpol.sdb"
   ```
5. **Sign out or reboot** for the new privilege to take effect.

## Verifying huge pages are active

- Run `whoami /priv` in Command Prompt or PowerShell. `SeLockMemoryPrivilege` should appear in the list (it shows as `Disabled` until a process requests it, which `factorio_alloc_windows` enables automatically at startup).
- [Launch Factorio with `FA_STATS=1`](TROUBLESHOOTING.md#compatibility-and-diagnostics), load your save and exit normally. Positive values under `1GiB HugePages` or `2MiB LargePages` indicate actual use. `4KiB committed` may also be positive.
- Check `peak-live` and `high-water` before increasing the budget. The privilege allows the allocator to request large pages, but fragmentation or low available memory can limit the amount Windows grants.
