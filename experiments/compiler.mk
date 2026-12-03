CHIBI0  := ../../build/chibi0
CHIBI   := ../../build/chibi
SCRIPTS := ../../scripts
ENTRY   := ../../build/entry.chibi
LIBRARY := $(filter-out ../../src/main.chibi, $(sort $(wildcard ../../src/*.chibi))) $(filter-out ../../src/kinds/generate.chibi, $(sort $(wildcard ../../src/kinds/*.chibi)))
x64     := $(sort $(wildcard ../../src/jit/x64_*.chibi))
arm64   := $(sort $(wildcard ../../src/jit/arm64_*.chibi))
BACKEND := $(if $(filter x86_64 amd64,$(shell uname -m)),x64,arm64)
C_ONLY  := ../../src/gdb_jit.c $(wildcard ../../vendor/*/*.c)
LIB     := -w -Dchibi_trap=chibi_trap_lib -Dchibi_context=chibi_context_lib
