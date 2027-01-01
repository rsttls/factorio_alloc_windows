// Starts like the game. The program is named after Factorio and imports version.dll, so
// Windows itself loads the proxy next to it and nothing else switches the allocator on.
#include "common.h"

#ifdef _MSC_VER
#pragma comment(lib, "version.lib")
#endif

static NOINLINE void test_hooks(void) {
    void *p = HeapAlloc(heap, 0, 600), *q = malloc(600);
    REQUIRE(p && q, "no memory");
    // Windows itself reports 600, the preset packs the slots from 592 to 624 bytes (FA_PACK_21)
    CHECK(HeapSize(heap, 0, p) == 624, "HeapSize is %llu, the heap is not replaced", (ull)HeapSize(heap, 0, p));
    CHECK(_msize(q) >= 600, "size of a malloc");
    CHECK(HeapFree(heap, 0, p), "HeapFree");
    free(q);
}

static void test_exports(HMODULE proxy) {
    static const char *const names[] = {
        "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA", "GetFileVersionInfoExW",
        "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA", "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW",
        "GetFileVersionInfoW", "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
        "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        CHECK(GetProcAddress(proxy, names[i]), "%s is missing", names[i]);
    }
}

static void test_forwarding(void) {
    DWORD zero = 0, size = GetFileVersionInfoSizeA("kernel32.dll", &zero);
    REQUIRE(size > 0, "no version of kernel32.dll, error %lu", GetLastError());
    void *data = malloc(size), *fixed = NULL;
    UINT len = 0;
    REQUIRE(data, "no memory");
    CHECK(GetFileVersionInfoA("kernel32.dll", 0, size, data), "GetFileVersionInfoA, error %lu", GetLastError());
    CHECK(VerQueryValueA(data, "\\", &fixed, &len), "VerQueryValueA");
    CHECK(fixed && len >= sizeof(VS_FIXEDFILEINFO) &&
          ((const VS_FIXEDFILEINFO *)fixed)->dwSignature == 0xfeef04bdU, "signature of the version");
    free(data);
}

int main(void) {
    HMODULE proxy = GetModuleHandleA("version.dll");
    setvbuf(stdout, NULL, _IONBF, 0);
    REQUIRE(proxy && GetProcAddress(proxy, "fa_malloc"), "the loaded version.dll is not the proxy");
    heap = GetProcessHeap();
    test_hooks();
    test_exports(proxy);
    test_forwarding();
    return test_finish("factorio_proxy");
}
