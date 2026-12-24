# factorio_alloc_windows tests

Every test is a normal program that loads the allocator and calls it through the same
imports that Factorio uses. The runner never lets a test lock large pages
(`FA_POOL_GB=-1` is exported), set `FA_POOL_GB=0` to run the tests with them.

```bash
cd tests
make test            # build everything and run the quick suite, about half a minute
./run.sh full        # quick suite plus long randomized runs
./run.sh matrix      # quick tests across 23 combinations of FA_* flags
./run.sh all         # everything above
```

This needs MinGW-w64, GNU Make and bash, for example in an MSYS2 shell. On Linux the
runner starts the programs with Wine, `WINE` selects another command for that.

`build.cmd` builds the same files with MSVC in an x64 Native Tools Command Prompt.
`run.sh` does not care which compiler was used and also runs in Git Bash.

Logs of every run are in `build/logs`. To run one test by hand, set `FA_FORCE_INIT=1`,
because the allocator starts on its own only in programs named after Factorio, and name
the library in `FA_TEST_LIB`:

```bat
cd tests\build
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

`fa_testing.c` includes `factorio_alloc_windows.c` directly (plus the hook file
`lib/fa_test_cb.c`), so it can read all of its static state, and adds
`fa_test_check_heap()`, a consistency check of the allocator state (page kinds against
the page and commit bitmaps, slab bitmaps against `free_count`, arena heaps, live page
counters), plus a few introspection functions declared in `lib/common.h`. Tests call it
at quiet points. Against the release builds these checks are skipped and only the
behavioural checks run.

It defines `FA_TESTING`, which enables two test only variables in the allocator:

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
| `decoder_patch` | the decoder of `FA_CB_OPT` finds the fields of the update functions of Factorio 2.0.77 and 2.1.23, a function with one changed byte is refused |
| `detours_cb` | the workers of `FA_CB_OPT` with these functions in all modes. Every item is updated once, in order and by the function of its class, for many batch sizes and distances |
| `process_exit` | the process ends while six threads allocate, also with statistics |
| `factorio_proxy` | a program named after Factorio imports `version.dll`, Windows loads the proxy and the allocator starts without any variable. All 17 functions of `version.dll` are exported and a version query reaches the real library |
| `other_program` | another program keeps its heap, the exported functions work, `fa_install_hooks` replaces the heap later |

`random_single` and `random_threads` keep the live blocks in a shadow model. Every block
is filled with a seeded pattern, which is verified before it is freed or reallocated. A
failing run prints its seed, for example `random_single 123 1000000`, and the same seed
reproduces it.

## GitHub Actions

`.github/workflows/tests.yml` builds the tests with MSVC and with MinGW-w64 and runs
every suite on each push and pull request, one parallel job per compiler and suite.
