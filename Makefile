ifeq ($(origin CC),default)
CC    := clang
endif
OS    := $(shell uname -s)
ARCH  := $(shell uname -m)

ifeq ($(OS),Darwin)
CHIBI_OS := macos
HOST     := -arch $(ARCH) -mmacosx-version-min=11.0
ROSETTA  := -arch x86_64 -mmacosx-version-min=11.0
PROFDATA ?= xcrun llvm-profdata
else
CHIBI_OS := linux
ifeq ($(ARCH),x86_64)
HOST     := -march=x86-64-v2
QEMU     := $(shell command -v qemu-aarch64-static)
endif
endif
PROFDATA ?= llvm-profdata

ifeq ($(ARCH),x86_64)
CHIBI_ARCH := x86_64
else
CHIBI_ARCH := arm64
endif
TARGET := $(CHIBI_ARCH)-$(CHIBI_OS)

WARN   := -std=c23 -Wall -Wextra -Werror
FAST   := $(WARN) -O3 -flto -falign-functions=64 $(HOST)
BENCH  := $(FAST) -DNDEBUG -pthread
CHECKS := -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -rdynamic
SAFE   := $(WARN) $(CHECKS) $(HOST)
ARM64  := $(WARN) -g -O1 -fsanitize=undefined -fsanitize-trap=all -fno-omit-frame-pointer -rdynamic --target=aarch64-linux-gnu
QUICK  := -std=c23 -O0 -w $(HOST)
LIB    := -w -Dchibi_trap=chibi_trap_lib

SOURCES := $(wildcard src/*.chibi src/*/*.chibi src/*/*/*.chibi)
C_ONLY  := src/jit/gdb_jit.c $(wildcard vendor/*/*.c)
TESTS   := test/*.c test/random/*.c

COMPILER   := $(or $(shell grep -xE '[0-9a-f]{40}' compiler.txt),$(error compiler.txt names no commit))
CACHE      := $(or $(XDG_CACHE_HOME),$(HOME)/.cache)/chibi/compilers
COMPILERS  := $(or $(shell mkdir -p $(CACHE) 2>/dev/null && echo $(CACHE)),$(CURDIR)/build/compilers)
HOST_CHIBI ?= $(COMPILERS)/$(COMPILER)-$(TARGET)

run: build/chibi
	build/chibi tokens test/hello.chibi

$(COMPILERS)/$(COMPILER)-$(TARGET):
	@git cat-file -e $(COMPILER) 2>/dev/null || git fetch -q --depth 1 origin $(COMPILER)
	@from=$$(git show $(COMPILER):compiler.txt 2>/dev/null); [ -z "$$from" ] || $(MAKE) -s COMPILER=$$from $(@D)/$$from-$(TARGET)
	@echo "building the compiler of commit $(COMPILER)"
	@mkdir -p build/$(COMPILER) $(@D)
	@git -C "$$(git rev-parse --show-toplevel)" archive $(COMPILER) | tar -xf - -C build/$(COMPILER)
	@$(MAKE) -s -C build/$(COMPILER) HOST_CHIBI=$(@D)/$$(git show $(COMPILER):compiler.txt 2>/dev/null)-$(TARGET) build/chibi-O0
	@cp build/$(COMPILER)/build/chibi-O0 $@.$$$$ && mv $@.$$$$ $@
	@rm -rf build/$(COMPILER)

build/chibi0: compiler.txt
	@mkdir -p build
	@[ -f $(HOST_CHIBI) ] || $(MAKE) -s $(HOST_CHIBI)
	@cp $(HOST_CHIBI) $@.new && mv $@.new $@

build/kinds-header: build/chibi0 test/kinds_header.chibi $(wildcard src/kinds/*.chibi)
	@CC=$(CC) build/chibi0 build -o $@ test/kinds_header.chibi

build/kinds.h: build/kinds-header
	@build/kinds-header $@

build/chibi.c: build/chibi0 $(SOURCES)
	@build/chibi0 c --release-fast -o $@ src

build/chibi: build/chibi.c $(C_ONLY)
	@$(CC) $(FAST) -fno-lto -w -g -o $@ build/chibi.c $(C_ONLY) -lm

build/chibi-O0: build/chibi.c $(C_ONLY)
	@$(CC) $(QUICK) -o $@ build/chibi.c $(C_ONLY) -lm

build/lib.c: build/chibi0 test/exports.chibi $(SOURCES)
	@build/chibi0 c -o $@ test/exports.chibi

test: build/lib.c build/kinds.h
	@build/chibi0 c --layouts -o build/layouts.c test/exports.chibi
	@$(CC) $(WARN) $(HOST) -D_DEFAULT_SOURCE -fsyntax-only $(foreach h,$(wildcard test/c/*.h),-include $(h)) build/layouts.c
	@$(CC) $(SAFE) $(LIB) -c -o build/lib.o build/lib.c
	@$(CC) $(SAFE) -DCHIBI_TEST_CC='"$(CC)"' -o build/test $(TESTS) build/lib.o $(C_ONLY) -lm
	@build/test
ifeq ($(OS) $(ARCH),Darwin arm64)
	@build/chibi0 c --target x86_64-macos -o build/lib-x86_64.c test/exports.chibi
	@$(CC) $(WARN) $(CHECKS) $(ROSETTA) $(LIB) -c -o build/lib-x86_64.o build/lib-x86_64.c
	@$(CC) $(WARN) $(CHECKS) $(ROSETTA) -DCHIBI_TEST_CC='"$(CC)"' -o build/test-x86_64 $(TESTS) build/lib-x86_64.o $(C_ONLY) -lm
	@CHIBI_TEST_SECONDS=180 arch -x86_64 build/test-x86_64
endif
ifneq ($(QEMU),)
	@build/chibi0 c --target arm64-linux -o build/lib-arm64.c test/exports.chibi
	@build/chibi0 c --target arm64-linux --layouts -o build/layouts-arm64.c test/exports.chibi
	@$(CC) $(WARN) --target=aarch64-linux-gnu -D_DEFAULT_SOURCE -fsyntax-only $(foreach h,$(wildcard test/c/*.h),-include $(h)) build/layouts-arm64.c
	@$(CC) $(ARM64) $(LIB) -c -o build/lib-arm64.o build/lib-arm64.c
	@$(CC) $(ARM64) -o build/test-arm64 $(TESTS) build/lib-arm64.o $(C_ONLY) -lm
	@CHIBI_TEST_SECONDS=180 QEMU_LD_PREFIX=/usr/aarch64-linux-gnu $(QEMU) build/test-arm64
endif

self-build: build/chibi
	@build/chibi c -o build/chibi.2.c src
	@$(CC) $(SAFE) -w -o build/chibi-2 build/chibi.2.c $(C_ONLY) -lm
	@build/chibi-2 c -o build/chibi.3.c src
	@cmp build/chibi.2.c build/chibi.3.c
	@echo "self-build: passed ($(TARGET))"
ifneq ($(QEMU),)
	@build/chibi c --target arm64-linux -o build/chibi-arm64.2.c src
	@$(CC) $(ARM64) -w -o build/chibi-arm64-2 build/chibi-arm64.2.c $(C_ONLY) -lm
	@QEMU_LD_PREFIX=/usr/aarch64-linux-gnu $(QEMU) build/chibi-arm64-2 c -o build/chibi-arm64.3.c src
	@cmp build/chibi-arm64.2.c build/chibi-arm64.3.c
	@echo "self-build: passed (arm64-linux)"
endif

sdl-layouts: build/chibi
	@CPATH=$(SDL3_INCLUDE) build/chibi c --layouts -o build/sdl-layouts.c test/sdl.chibi
	@$(CC) $(HOST) -std=gnu11 -fsyntax-only -I$(SDL3_INCLUDE) build/sdl-layouts.c
ifeq ($(OS) $(ARCH),Darwin arm64)
	@CPATH=$(SDL3_INCLUDE) build/chibi c --target x86_64-macos --layouts -o build/sdl-layouts-x86_64.c test/sdl.chibi
	@$(CC) $(ROSETTA) -std=gnu11 -fsyntax-only -I$(SDL3_INCLUDE) build/sdl-layouts-x86_64.c
endif
ifneq ($(QEMU),)
	@CPATH=$(SDL3_INCLUDE) build/chibi c --target arm64-linux --layouts -o build/sdl-layouts-arm64.c test/sdl.chibi
	@$(CC) --target=aarch64-linux-gnu -std=gnu11 -fsyntax-only -I$(SDL3_INCLUDE) build/sdl-layouts-arm64.c
endif
	@echo "sdl-layouts: passed"

translator:
	@mkdir -p build
	@$(CC) $(WARN) -g -O2 -o build/translate translate/*.c

bench: build/chibi0 build/kinds.h
	@build/chibi0 c --release-fast -o build/lib-fast.c test/exports.chibi
	@$(CC) $(BENCH) -fno-lto $(LIB) -c -o build/lib-fast.o build/lib-fast.c
	@$(CC) $(BENCH) -o build/bench bench/*.c test/random/*.c build/lib-fast.o $(C_ONLY) -lm
	@$(CC) $(BENCH) -fno-lto -fprofile-instr-generate $(LIB) -c -o build/lib-train.o build/lib-fast.c
	@$(CC) $(BENCH) -fprofile-instr-generate -o build/bench-train bench/*.c test/random/*.c build/lib-train.o $(C_ONLY) -lm
	@LLVM_PROFILE_FILE=build/bench.profraw build/bench-train train
	@$(PROFDATA) merge -o build/bench.profdata build/bench.profraw
	@$(CC) $(BENCH) -fno-lto -fprofile-instr-use=build/bench.profdata $(LIB) -c -o build/lib-pgo.o build/lib-fast.c
	@$(CC) $(BENCH) -fprofile-instr-use=build/bench.profdata -Wno-profile-instr-unprofiled -o build/bench-pgo bench/*.c test/random/*.c build/lib-pgo.o $(C_ONLY) -lm
	@echo "plain build"
	@build/bench
	@echo
	@echo "PGO build, trained on other generated programs"
	@build/bench-pgo

clean:
	rm -rf build

.PHONY: run test self-build translator bench clean
