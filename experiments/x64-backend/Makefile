CC    := clang
BUILD := ../../build
TEST  := ../../test/backend_programs.c ../../test/ir_reference.c
FLAGS := -std=c23 -g -O1 -Wall -Wextra -Werror -Wno-unused-function -DCHIBI_JIT_X64
include ../compiler.mk

check:
	@mkdir -p $(BUILD)
	@$(MAKE) -s -C ../.. build/chibi0 build/kinds.h
	@$(CHIBI0) c -o $(BUILD)/lib-x64.c $(EXPORTS)
	@$(CC) -std=c23 -g -O1 $(LIB) -c -o $(BUILD)/lib-x64.o $(BUILD)/lib-x64.c
	@$(CC) $(FLAGS) -o $(BUILD)/x64-check check.c $(BUILD)/lib-x64.o $(C_ONLY) $(TEST) -lm
	@$(BUILD)/x64-check $(ARGS)

output:
	@mkdir -p $(BUILD)
	@sed 's/REF_/O0_/' ../arm64-backend/reference.c > $(BUILD)/x64_reference_o0.c
	@sed 's/REF_/O2_/' ../arm64-backend/reference.c > $(BUILD)/x64_reference_o2.c
	@$(CC) -O0 -c $(BUILD)/x64_reference_o0.c -o $(BUILD)/x64_reference_o0.o
	@$(CC) -O2 -c $(BUILD)/x64_reference_o2.c -o $(BUILD)/x64_reference_o2.o
	@$(MAKE) -s -C ../.. build/chibi0 build/kinds.h
	@$(CHIBI0) c -o $(BUILD)/lib-x64.c $(EXPORTS)
	@$(CC) -std=c23 -O2 -march=x86-64-v2 $(LIB) -c -o $(BUILD)/lib-x64-o2.o $(BUILD)/lib-x64.c
	@$(CC) -std=c23 -O2 -DNDEBUG -DCHIBI_JIT_X64 -march=x86-64-v2 -o $(BUILD)/x64-output ../arm64-backend/output.c $(BUILD)/x64_reference_o0.o $(BUILD)/x64_reference_o2.o $(BUILD)/lib-x64-o2.o $(C_ONLY) -lm
	@$(BUILD)/x64-output

encode:
	@$(MAKE) -s -C ../.. build/chibi0
	@rm -rf $(BUILD)/encode && mkdir -p $(BUILD)/encode
	@cp -R ../../src $(BUILD)/encode/src
	@cp encodings.chibi $(BUILD)/encode/src/jit/x64/
	@printf 'import "src/jit/x64"\n\nx64.print_encodings()\n' > $(BUILD)/encode/main.chibi
	@CC=$(CC) $(CHIBI0) build -o $(BUILD)/x64-encode $(BUILD)/encode/main.chibi
	@$(BUILD)/x64-encode > $(BUILD)/x64-encode.txt
	@$(MAKE) -s -C ../.. build/chibi
	@$(CHIBI) run $(SCRIPTS)/check-x64-encodings.chibi $(BUILD)/x64-encode.txt

.PHONY: check output encode
