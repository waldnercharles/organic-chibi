CHIBI0  := ../../build/chibi0
CHIBI   := ../../build/chibi
SCRIPTS := ../../scripts
EXPORTS := ../../test/exports.chibi
C_ONLY  := ../../src/jit/gdb_jit.c $(wildcard ../../vendor/*/*.c)
LIB     := -w -Dchibi_trap=chibi_trap_lib
