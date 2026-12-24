// Invalid frees must end the process instead of corrupting the heap.
// Each case runs in a process of its own, which gets the number of the case.
#include "common.h"

enum { SURVIVED = 100, NOT_STARTED = 101 };

static char *small_block, *large_block;

static void free_twice(void *p) {
    HeapFree(heap, 0, p);
    HeapFree(heap, 0, p);
}

static void double_free_small(void) { free_twice(small_block); }
static void double_free_large(void) { free_twice(large_block); }
static void free_interior_small(void) { HeapFree(heap, 0, small_block + 16); }
static void free_interior_large(void) { HeapFree(heap, 0, large_block + 16); }
static void free_tail_page_large(void) { HeapFree(heap, 0, large_block + 65536); }

static void realloc_after_free(void) {
    HeapFree(heap, 0, small_block);
    small_block = (char *)HeapReAlloc(heap, 0, small_block, 5000);
}

// The process ends here, a check at the end of the thread would be too late
static DWORD WINAPI worker_free(void *p) {
    HeapFree(heap, 0, p);
    ExitProcess(SURVIVED);
}

static DWORD WINAPI worker_double_free(void *p) {
    HeapFree(heap, 0, p);
    return worker_free(p);
}

static void on_worker(LPTHREAD_START_ROUTINE fn, void *p) {
    HANDLE t = CreateThread(NULL, 0, fn, p, 0, NULL);
    if (!t) ExitProcess(NOT_STARTED);
    WaitForSingleObject(t, INFINITE);
}

static void double_free_on_worker(void) { on_worker(worker_double_free, small_block); }

static void double_free_main_then_worker(void) {
    HeapFree(heap, 0, small_block);
    on_worker(worker_free, small_block);
}

typedef struct {
    const char *name;
    void (*fn)(void);
} Case;

static const Case cases[] = {
    { "double free of a small block",                double_free_small },
    { "double free of a large span",                 double_free_large },
    { "free of an interior pointer in a slab",       free_interior_small },
    { "free of an interior pointer in a large span", free_interior_large },
    { "free of a later page of a large span",        free_tail_page_large },
    { "realloc after free",                          realloc_after_free },
    { "double free on one worker thread",            double_free_on_worker },
    { "double free, main thread then worker",        double_free_main_then_worker }
};
enum { CASES = sizeof(cases) / sizeof(cases[0]) };

// The block is in a slab with live neighbours
static NOINLINE void run_case(int i) {
    static char *v[3000];
    for (int k = 0; k < 3000; k++) v[k] = (char *)HeapAlloc(heap, 0, 200);
    small_block = v[1500];
    large_block = (char *)HeapAlloc(heap, 0, 1000000);
    if (!small_block || !large_block) ExitProcess(NOT_STARTED);
    cases[i].fn();
    ExitProcess(SURVIVED);
}

static DWORD run_child(int i) {
    char exe[MAX_PATH], cmd[MAX_PATH + 32];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = NOT_STARTED;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    sprintf(cmd, "\"%s\" %d", exe, i);
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return code;
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, SURVIVED);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

int main(int argc, char **argv) {
    test_start();
    if (argc > 1) run_case(atoi(argv[1]));
    for (int i = 0; i < CASES; i++) {
        DWORD code = run_child(i);
        int stopped = code != 0 && code != SURVIVED && code != NOT_STARTED && code != STATUS_ACCESS_VIOLATION;
        CHECK(stopped, "%s, exit code 0x%lx", cases[i].name, code);
        if (stopped) printf("  ended as expected: %s\n", cases[i].name);
    }
    return test_finish("invalid_free");
}
