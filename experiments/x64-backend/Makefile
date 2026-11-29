CC    := clang
BUILD := ../../build
SRC   := ../../src/native.c ../../src/symfile.c ../../src/gdb_jit.c ../../src/jit.c ../../src/check.c ../../src/exact.c ../../src/lexer.c ../../src/parser.c ../../src/arena.c ../../src/names.c ../../src/str.c ../../vendor/xxhash/xxhash.c
TEST  := ../../test/backend_programs.c ../../test/ir_reference.c
FLAGS := -std=c23 -g -O1 -Wall -Wextra -Werror -Wno-unused-function -DCHIBI_JIT_X64

check:
	@mkdir -p $(BUILD)
	@$(CC) $(FLAGS) -o $(BUILD)/x64-check check.c $(SRC) $(TEST) -lm
	@$(BUILD)/x64-check $(ARGS)

cases:
	@mkdir -p $(BUILD)
	@$(CC) $(FLAGS) -rdynamic -o $(BUILD)/x64-cases cases.c ../../test/arm64_test.c $(SRC) $(TEST) ../../test/vectors.c ../../test/random/*.c -lm
	@$(BUILD)/x64-cases

output:
	@mkdir -p $(BUILD)
	@sed 's/REF_/O0_/' ../arm64-backend/reference.c > $(BUILD)/x64_reference_o0.c
	@sed 's/REF_/O2_/' ../arm64-backend/reference.c > $(BUILD)/x64_reference_o2.c
	@$(CC) -O0 -c $(BUILD)/x64_reference_o0.c -o $(BUILD)/x64_reference_o0.o
	@$(CC) -O2 -c $(BUILD)/x64_reference_o2.c -o $(BUILD)/x64_reference_o2.o
	@$(CC) -std=c23 -O2 -DNDEBUG -DCHIBI_JIT_X64 -march=x86-64-v2 -o $(BUILD)/x64-output ../arm64-backend/output.c $(BUILD)/x64_reference_o0.o $(BUILD)/x64_reference_o2.o $(SRC)
	@$(BUILD)/x64-output

encode:
	@mkdir -p $(BUILD)
	@$(CC) $(FLAGS) -o $(BUILD)/x64-encode encode.c
	@$(BUILD)/x64-encode > $(BUILD)/x64-encode.txt
	@python3 encode.py $(BUILD)/x64-encode.txt

.PHONY: check cases output encode
