# factorio_alloc_windows tests

Use this branch only with Factorio 2.1.28 win64. The allocator tests run without the game. The optional [correctness scenario](#factorio-2128-correctness-checks) uses the Windows game under Wine.

## Running the tests

From the repository root, use MinGW-w64, GNU Make and Bash. The runner defaults to `FA_POOL_GB=-1` to avoid locking large pages. It honors an explicit value such as `FA_POOL_GB=0`.

```bash
cd tests
make test            # build everything and run all tests but the randomized runs
make quick           # the same with the quick suite
./run.sh full        # quick suite plus long randomized runs
./run.sh matrix      # quick tests across 26 combinations of FA_* flags
./run.sh all         # everything above
./run.sh all_features # all without random_* and the other long runs, as make test
```

As many tests as the CPU has threads run side by side. `-j8` of `make` or `JOBS=8` of `run.sh` sets another number, `JOBS=1` runs them one after the other.

In MSYS2, use `make test CC=gcc` if the compiler is named `gcc`. On Linux the runner starts the programs with Wine. Set `WINE` to choose another command.

`build.cmd` builds the same files with MSVC in an x64 Native Tools Command Prompt.
`run.sh` does not care which compiler was used and also runs in Git Bash.

Logs are in `tests/build/logs`. Programs named `factorio*` get the full `FA_ALL_OPT=1` preset by default. Forcing initialization in other executables enables the allocator while leaving game hooks off unless explicitly requested. To run a test by hand from the repository root, open a fresh Command Prompt and specify the test library.

```bat
cd tests\build
set FA_POOL_GB=-1
set FA_FORCE_INIT=1
set FA_TEST_LIB=fa_test.dll
random_threads.exe 2 3 6 60000
```

`cases/` holds the test programs, `lib/` the shared headers and the test build
of the allocator.

## Builds

| Library | Purpose |
| :--- | :--- |
| `fa_release.dll` | release build without test hooks |
| `version.dll` | the same as a proxy, built with `-DFA_PROXY_VERSION` |
| `fa_test.dll` | same flags, built from `lib/fa_testing.c` with the hooks below |

`fa_testing.c` includes `factorio_alloc_windows.c` directly (plus
`lib/fa_test_cb.c` and `lib/fa_test_opts.c`), so it can read all of its static state, and adds
`fa_test_check_heap()`, a consistency check of the allocator state (page kinds against
the page and commit bitmaps, slab bitmaps against `free_count`, arena heaps, live page
counters), plus a few introspection functions declared in `lib/common.h`. Tests call it
at quiet points. Against the release builds these checks are skipped and only the
behavioural checks run.

The `FA_TESTING` build supports two extra environment variables.

| Variable | Effect |
| :--- | :--- |
| `FA_TEST_POOL_MB` | caps the pool size, used to test pool exhaustion |
| `FA_TEST_FAIL_HUGE` | `1` simulates failed large pages, `2` also a failed restore of the address range. It has no effect without `SeLockMemoryPrivilege`, so no suite uses it |

## Tests

| Test | What it covers |
| :--- | :--- |
| `api` | all sizes up to 4 KiB and many above, zeroed memory, `HeapSize`, a realloc matrix with and without moving, the last error, impossible sizes, private heaps, blocks from before the hooks, an alignment matrix up to 1 MiB, functions of the CRT, memory released by a shrinking realloc |
| `random_single` | randomized run on the main thread against a shadow model, see below. No block may be left in the end |
| `random_threads` | randomized run on many threads, blocks move between threads, threads are recreated every round, also with a 64 MiB pool that runs out |
| `invalid_free` | double free, interior pointers and realloc after free must end the process at once, also on a worker thread |
| `thread_churn` | short lived threads must not leave pages behind |
| `size_classes` | slot sizes with `FA_A600`, `FA_ODD64`, `FA_TIGHT`, `FA_A48` and `FA_ALLOW_8B` |
| `trim` | idle memory goes back to Windows while other threads allocate, neighbours keep their contents, nothing goes back with `FA_TRIM=0` |
| `sym_grouping` | calls of one function share an arena, functions do not, also behind wrappers like those of the static CRT. Every call has its own arena with `FA_SYM=0` and `FA_PC_SHIFT=0` |
| `decoder_patch` | Historical 2.0.77 and 2.1.23 code samples exercise the control behavior decoder and rejection of a one-byte mutation. These are test fixtures only. |
| `detours_cb` | the workers of `FA_CB_OPT` with these functions in all modes. Every item is updated once, in order and by the function of its class, for many batch sizes and distances |
| `factorio_preset` | Default preset, alias priority, individual overrides and rejection of an unsupported PE. |
| `opts` | Ordered circuit wakeups and power draws, inserter iterator changes, collector blend bounds and a full spline recurrence. Grouped patch failure, truncated priority tables, entity iterator changes and unsupported loops. On AVX2 CPUs it checks rounding, replay fallback, worker ownership and cleanup. On BMI2 CPUs it checks wrapped chart deques, dirty boundaries, negative radar coordinates, ties, holes and pending sectors. |
| `process_exit` | the process ends while six threads allocate, also with statistics |
| `factorio_proxy` | a program named after Factorio imports `version.dll`, Windows loads the proxy and the allocator starts without any variable. All 17 functions of `version.dll` are exported and a version query reaches the real library |
| `other_program` | another program keeps its heap, the exported functions work, `fa_install_hooks` replaces the heap later |

`random_single` and `random_threads` keep the live blocks in a shadow model. Every block
is filled with a seeded pattern, which is verified before it is freed or reallocated. A
failing run prints its seed, for example `random_single 123 1000000`, and the same seed
reproduces it.

## Factorio 2.1.28 correctness checks

On Linux with Wine, run this optional test from the repository root after building
`version.dll`. The Windows 2.1.28 zip distribution, AVX2, BMI2 and a CPU compatible with the proxy build are required.

```bash
bash tests/factorio.sh ~/tmp/Factorio_2.1.28/bin/x64/factorio.exe
```

The second argument optionally selects another proxy such as `portable/version.dll`.
The script copies the executable and configuration template into a new directory under
`tests/build`, reads the installation's data directory and uses a private scenario,
mod directory and write path. Set `WINEPREFIX` to select a separate Wine environment.

The script clears inherited `FA_*` settings and runs unmodified Factorio first. It then loads the proxy with `FA_POOL_GB=-1` and `FA_STATS=2` and checks five configurations.

| Run | What it checks |
| :--- | :--- |
| `default` | With `FA_ALL_OPT` unset, the Windows preset activates, including nine entity loops. |
| `allocator` | `FA_ALL_OPT=0` keeps the allocator and turns all twelve game modes off. |
| `workers` | `FA_EN_WINDOW_MIN=256` exercises parallel work on the small map. `FA_RADAR_SCAN=0` leaves chart lookups active. |
| `verify` | Explicit `FA_ALL_OPT=1` with sparse and parallel verification, a lower worker threshold and deeper entity prefetching. Both verification counters must show checks with zero mismatches. |
| `window` | `FA_ALL_OPT=0` with `FA_EN_WINDOW=5` and a lower threshold exercises four-way work without sparse replay. |

Each proxy run must match the unmodified game's 220 samples of stored energy, research and radar progress, plus the coordinates and tick of each scanned sector. The test compares sampled state only. It does not establish a full-save checksum or measure performance.

### Jumps into patched code

`hook_targets.py` checks that no branch or jump table of the game leads into the middle of the bytes which a patch replaces. It needs Windows, Python, the MSVC build (`build/version_test.dll`) and `dumpbin`. It asks a private copy of the game for all patched sites with `FA_TEST_HOOK_SITES=1` and `--version`. Function names appear if `factorio.pdb` is next to the program.

```bat
python tests\hook_targets.py C:\path\to\Factorio\bin\x64\factorio.exe
```

## GitHub Actions

`.github/workflows/tests.yml` builds the tests with MSVC and with MinGW-w64 and runs
`quick`, `full` and `matrix` on each push and pull request. The game scenario is a separate local check.
