// Named like the game so the real preset default is tested.
#include "common.h"

int main(int argc, char **argv) {
    test_start();
    int (__cdecl *preset)(int);
    test_find(&preset, "fa_test_preset", 1);
    REQUIRE(argc == 2 && preset(atoi(argv[1])), "unexpected preset or unguarded hook");
    return test_finish("factorio_preset");
}
