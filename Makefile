# Builds with MinGW-w64, on Windows or on Linux. docs/BUILDING.md has the commands for MSVC.
ifeq ($(origin CC),default)
CC       := x86_64-w64-mingw32-gcc
endif
CFLAGS   ?= -O3 -march=native -Wall -Wextra -Werror
FA_FLAGS := -shared
SRCS     := factorio_alloc_windows.c $(wildcard src/*.h src/*.c)
TARGETS  := version.dll version_relaxed.dll factorio_alloc.dll

PORTABLE_ARCH    ?= x86-64-v3
PORTABLE_TARGETS := $(addprefix portable/,$(TARGETS))
PORTABLE_CFLAGS  := -O3 -march=$(PORTABLE_ARCH) -Wall -Wextra -Werror

.PHONY: all portable test clean
all: $(TARGETS)

version.dll portable/version.dll: FA_FLAGS += -DFA_PROXY_VERSION
version_relaxed.dll portable/version_relaxed.dll: FA_FLAGS += -DFA_PROXY_VERSION -DFA_DEFAULT_RELAXED=1

$(TARGETS): $(SRCS)
	$(CC) $(CFLAGS) $(FA_FLAGS) factorio_alloc_windows.c -o $@

portable: $(PORTABLE_TARGETS)

# The proxy has to keep its name, so the portable build has its own directory
$(PORTABLE_TARGETS): $(SRCS)
	mkdir -p portable
	$(CC) $(PORTABLE_CFLAGS) $(FA_FLAGS) factorio_alloc_windows.c -o $@

test:
	$(MAKE) -C tests test

clean:
	rm -f $(TARGETS)
	rm -rf portable
	$(MAKE) -C tests clean
