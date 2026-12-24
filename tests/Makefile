# factorio_alloc_windows test suite with MinGW-w64, see README.md in this directory
ifeq ($(origin CC),default)
CC    := x86_64-w64-mingw32-gcc
endif
B     := build
SRC   := ../factorio_alloc_windows.c
DEPS  := $(SRC) $(wildcard ../src/*.h ../src/*.c)
TSRC  := lib/fa_testing.c
TDEPS := $(wildcard lib/*.c lib/*.h)

LIB_FLAGS := -O3 -march=native -Wall -Wextra -Werror -shared
T_FLAGS   := -O2 -g -Wall -Wextra -Wno-unused-function -Ilib
HEADERS   := $(wildcard lib/*.h)

LIBS  := $(B)/fa_release.dll $(B)/version.dll $(B)/fa_test.dll
TESTS := $(patsubst cases/%.c,$(B)/%.exe,$(wildcard cases/*.c))

.PHONY: all test quick full matrix clean
all: $(LIBS) $(TESTS)

# Release builds, without test hooks
$(B)/fa_release.dll: $(DEPS) | $(B)
	$(CC) $(LIB_FLAGS) $(SRC) -o $@

$(B)/version.dll: $(DEPS) | $(B)
	$(CC) $(LIB_FLAGS) -DFA_PROXY_VERSION $(SRC) -o $@

$(B)/fa_test.dll: $(TSRC) $(TDEPS) $(DEPS) | $(B)
	$(CC) $(LIB_FLAGS) $< -o $@

$(B)/%.exe: cases/%.c $(HEADERS) | $(B)
	$(CC) $(T_FLAGS) $< -o $@ $(LDLIBS)

$(B)/factorio_proxy.exe: LDLIBS := -lversion

$(B):
	mkdir -p $@

test quick: all
	bash run.sh quick

full matrix: all
	bash run.sh $@

clean:
	rm -rf $(B)
