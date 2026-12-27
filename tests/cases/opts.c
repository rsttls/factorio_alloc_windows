#include "common.h"

int main(void) {
    test_start();
    int (__cdecl *run)(void);
    test_find(&run, "fa_test_opts", 1);
    int line = run();
    REQUIRE(!line, "fa_test_opts.c line %d", line);
    return test_finish("opts");
}
