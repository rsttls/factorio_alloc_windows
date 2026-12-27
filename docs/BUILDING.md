# Building and testing

[Back to README](../README.md)

## Building (Windows x64)

Building requires only the Windows SDK / MSVC or MinGW-w64. MinGW builds can also import the Windows C runtime (`msvcrt.dll`).

### Drop-in `version.dll` proxy (recommended)

- **MSVC** (x64 Native Tools Command Prompt for VS):
  ```bat
  cl /O2 /GL /MT /LD /DFA_PROXY_VERSION factorio_alloc_windows.c /Fe:version.dll
  ```
- **MinGW-w64** (MSYS2 UCRT64 / MINGW64 or Linux cross-compiler):
  ```bash
  x86_64-w64-mingw32-gcc -O3 -march=native -Wall -Wextra -shared -DFA_PROXY_VERSION factorio_alloc_windows.c -o version.dll
  ```

### Standalone injectable DLL

Omit `-DFA_PROXY_VERSION`:

```bat
cl /O2 /GL /MT /LD factorio_alloc_windows.c /Fe:factorio_alloc.dll
```

### Make

With MinGW-w64 and GNU Make, one command builds both libraries in an MSYS2 shell on Windows or on Linux:

```bash
make            # version.dll and factorio_alloc.dll, optimized for the build machine
make portable   # the same in portable/, targeting x86-64-v3
```

The native build uses `-march=native`. For another CPU, use the portable build or set `PORTABLE_ARCH` to a compatible architecture (for example `x86-64`).

## Source layout

The source modules in `src/` are compiled through `factorio_alloc_windows.c`, so every build command names only that file. Modules with the same name as in the Linux project hold the same parts. Only the Windows version has:

- `src/fa_compiler.h` — compiler intrinsics and differences between MSVC, Clang-CL, and MinGW-w64.
- `src/fa_hooks.c` — PE IAT hooking.
- `src/fa_dll.c` — `DllMain` and `version.dll` proxy exports.

## Testing

`make test` builds the test suite and runs it in about half a minute. See [tests/README.md](../tests/README.md) for requirements, MSVC builds (`tests/build.cmd`), Wine execution on Linux, and additional suites (`full`, `matrix`, `all`).
