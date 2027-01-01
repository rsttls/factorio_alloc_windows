# Building and testing

[Back to README](../README.md)

## Building

Use the `2.1.28` branch only with Factorio 2.1.28 on x86-64 Windows. Build from the repository root with MinGW-w64 or MSVC. The preset is selected at launch, so no additional compiler flag is needed for `FA_ALL_OPT=1`.

### MinGW-w64 and GNU Make

On Linux with the MinGW-w64 cross-compiler, use the following commands.

```bash
make            # version.dll, version_relaxed.dll and factorio_alloc.dll for the build machine
make portable   # all three libraries in portable/, targeting x86-64-v3
```

In an MSYS2 UCRT64 or MINGW64 shell where the compiler is named `gcc`, use `make CC=gcc` and `make portable CC=gcc`. To compile just the proxy directly, run this command in that shell.

```bash
gcc -O3 -march=native -Wall -Wextra -Werror -shared -DFA_PROXY_VERSION factorio_alloc_windows.c -o version.dll
```

The native build uses `-march=native`. The portable build requires an x86-64-v3 CPU by default. For older CPUs, run `make -B portable PORTABLE_ARCH=x86-64`. The `-B` forces a rebuild if the output already exists. Energy hooks still require AVX2 and radar hooks require BMI2.

### MSVC

In an x64 Native Tools Command Prompt for Visual Studio with the Windows SDK installed, build the proxy and standalone library as follows.

```bat
cl /O2 /GL /MT /LD /DFA_PROXY_VERSION factorio_alloc_windows.c /Fe:version.dll
cl /O2 /GL /MT /LD /DFA_PROXY_VERSION /DFA_DEFAULT_RELAXED=1 factorio_alloc_windows.c /Fe:version_relaxed.dll
cl /O2 /GL /MT /LD factorio_alloc_windows.c /Fe:factorio_alloc.dll
```

## Installing

Follow the [quick start](../README.md#quick-start) with just `version.dll` or `portable/version.dll`. The proxy loads at startup, before simulation begins. The standalone `factorio_alloc.dll` lacks the version proxy exports. Avoid loading it into a running game because other threads could be executing the instructions that the preset replaces.

## Source layout

The source modules in `src/` compile through `factorio_alloc_windows.c`. Compile only that entry point. The Windows port uses `fa_compiler.h` for compiler intrinsics, `fa_hooks.c` for import hooks and `fa_dll.c` for the DLL entry point and proxy exports. See [technical internals](INTERNALS.md) for the game hooks.

## Testing

Run `make test` for all tests but the randomized runs, including preset, circuit, energy, entity, radar, chart and collector regression checks. Run `make -C tests quick` for the short suite, `make -C tests full` for the extended randomized suite or `make -C tests matrix` for allocator flag combinations. The [Factorio 2.1.28 correctness checks](../tests/README.md#factorio-2128-correctness-checks) require a local Windows game installation and Wine. See [tests/README.md](../tests/README.md) for MSVC and MinGW-w64 test builds.
