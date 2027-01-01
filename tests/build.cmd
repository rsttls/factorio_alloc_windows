@echo off
rem Builds the tests with MSVC. Run it in an x64 Native Tools Command Prompt for VS.
setlocal
cd /d "%~dp0"
if not exist build mkdir build
set FLAGS=/nologo /O2 /GL /MT /W3 /Fobuild\
cl %FLAGS% /LD ..\factorio_alloc_windows.c /Fe:build\fa_release.dll || exit /b 1
cl %FLAGS% /LD /DFA_PROXY_VERSION ..\factorio_alloc_windows.c /Fe:build\version.dll || exit /b 1
cl %FLAGS% /LD /DFA_PROXY_VERSION /DFA_DEFAULT_RELAXED=1 ..\factorio_alloc_windows.c /Fe:build\version_relaxed.dll || exit /b 1
cl %FLAGS% /LD lib\fa_testing.c /Fe:build\fa_test.dll || exit /b 1
cl %FLAGS% /LD /DFA_DEFAULT_RELAXED=1 lib\fa_testing.c /Fe:build\fa_test_relaxed.dll || exit /b 1
cl %FLAGS% /LD /DFA_PROXY_VERSION lib\fa_testing.c /Fe:build\version_test.dll || exit /b 1
for %%c in (cases\*.c) do (
    cl %FLAGS% /Ilib %%c /Fe:build\%%~nc.exe || exit /b 1
)
