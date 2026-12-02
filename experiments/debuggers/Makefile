CC      := clang
GDB     := gdb
LLDB    := lldb
BUILD   := ../../build
FLAGS   := -std=c23 -g -O1 -Wall -Wextra -Werror -Wno-unused-function
include ../compiler.mk

gdb: host
	@python3 check.py gdb $(GDB) $(BUILD)/debugger-host

lldb: host
	@python3 check.py lldb $(LLDB) $(BUILD)/debugger-host

host:
	@mkdir -p $(BUILD)
	@$(MAKE) -s -C ../.. build/chibi0 build/entry.chibi build/kinds.chibi
	@$(CHIBI0) c -o $(BUILD)/lib-host.c $(ENTRY) $(LIBRARY) $($(BACKEND))
	@$(CC) -std=c23 -g -O1 $(LIB) -c -o $(BUILD)/lib-host.o $(BUILD)/lib-host.c
	@$(CC) $(FLAGS) -o $(BUILD)/debugger-host host.c $(BUILD)/lib-host.o $(C_ONLY) -lm

.PHONY: gdb lldb host
