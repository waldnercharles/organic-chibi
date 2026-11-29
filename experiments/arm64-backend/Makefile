ifeq ($(origin CC),default)
CC     := clang
endif
BUILD  := ../../build
SRC    := ../../src/native.c ../../src/symfile.c ../../src/gdb_jit.c ../../src/jit.c ../../src/check.c ../../src/exact.c ../../src/lexer.c ../../src/parser.c ../../src/arena.c ../../src/names.c ../../src/str.c ../../vendor/xxhash/xxhash.c
CORPUS := /tmp/check-bodies-corpus
HOST   := $(if $(filter x86_64 amd64,$(shell uname -m)),-march=x86-64-v2,)

run:
	@mkdir -p $(BUILD) $(CORPUS)
	@python3 ../check-bodies/gen.py 200 100 $(CORPUS)
	@$(CC) -std=c23 -Wall -Wextra -Werror -O3 -flto -DNDEBUG -DCHIBI_JIT_ARM64 -falign-functions=64 $(HOST) -o $(BUILD)/arm64-backend bench.c $(SRC)
	@$(BUILD)/arm64-backend $(CORPUS)/*.chibi

real:
	@mkdir -p $(BUILD)
	@$(CC) -std=c23 -Wall -Wextra -Werror -O3 -flto -DNDEBUG -DCHIBI_JIT_ARM64 -falign-functions=64 -rdynamic $(HOST) -o $(BUILD)/arm64-backend-real bench.c $(SRC)
	@$(BUILD)/arm64-backend-real ../../build/translated/entry.chibi ../../build/translated/host/*.chibi

output:
	@mkdir -p $(BUILD)
	@sed 's/REF_/O0_/' reference.c > $(BUILD)/reference_o0.c
	@sed 's/REF_/O2_/' reference.c > $(BUILD)/reference_o2.c
	@$(CC) -O0 -c $(BUILD)/reference_o0.c -o $(BUILD)/reference_o0.o
	@$(CC) -O2 -c $(BUILD)/reference_o2.c -o $(BUILD)/reference_o2.o
	@$(CC) -std=c23 -O2 -DNDEBUG -o $(BUILD)/arm64-output output.c $(BUILD)/reference_o0.o $(BUILD)/reference_o2.o $(SRC)
	@$(BUILD)/arm64-output

codehash:
	@mkdir -p $(BUILD) $(CORPUS)
	@python3 ../check-bodies/gen.py 200 100 $(CORPUS) > /dev/null
	@python3 extract.py $(BUILD)/extracted.bin ../../test/jit_test.c ../../test/c_source_test.c ../../test/driver_test.c
	@clang -std=c23 -w -O2 -DCHIBI_JIT_ARM64 -o $(BUILD)/codehash codehash.c $(SRC) ../../test/backend_programs.c ../../test/random/program.c ../../test/random/code.c
	@setarch -R $(BUILD)/codehash 3000 $(BUILD)/extracted.bin $(CORPUS)/*.chibi > $(BUILD)/codehash.txt
	@echo "codehash: $(BUILD)/codehash.txt"

.PHONY: run real output codehash
