# Huge-page configuration

[Back to README](../README.md)

Without `SeLockMemoryPrivilege`, `factorio_alloc_windows` automatically falls back to standard 4 KiB demand-committed pages (still providing call-site arena isolation, 64B/odd-64B anti-aliasing, and lock-free worker TLS). Enabling `SeLockMemoryPrivilege` unlocks true 1 GiB Huge Pages and 2 MiB Large Pages.

## Windows 10 / 11 Pro & Enterprise (`secpol.msc`)

1. Press `Win+R`, run `secpol.msc` (or `gpedit.msc`).
2. Navigate to **Local Policies → User Rights Assignment → Lock pages in memory**.
3. Add your Windows user account, click **OK**, and **sign out or reboot**.

## Windows 10 / 11 Home (built-in `secedit`)

Windows Home uses the same kernel as Pro and fully supports 1 GiB / 2 MiB large pages—it only lacks the `secpol.msc` GUI. You can grant `SeLockMemoryPrivilege` from an **Administrator Command Prompt**:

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

## Verifying huge pages are active

- Run `whoami /priv` in Command Prompt or PowerShell. `SeLockMemoryPrivilege` should appear in the list (it shows as `Disabled` until a process requests it, which `factorio_alloc_windows` enables automatically at startup).
- Run Factorio once with `FA_STATS=1`; the exit summary should report `1GiB HugePages: X.XX GiB` instead of `4KiB committed`.

## Sizing and overflow

Because `FA_LAZY=1` is enabled by default, `factorio_alloc_windows` only locks the 1 GiB slices your save actually touches (auto-sized up to 16 GiB while leaving ≥4 GiB headroom for Windows and capped at 60% of RAM). On very large multi-planet Space Age saves exceeding 16 GiB, set `FA_POOL_GB` higher (up to `128`) or let overflow spill seamlessly into 4 KiB demand-committed pages. Set `FA_POOL_GB=-1` to disable huge and large pages.
