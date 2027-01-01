ifeq ($(origin CC),default)
CC     := clang
endif
BUILD  := ../../build
CORPUS := /tmp/check-bodies-corpus
HOST   := $(if $(filter x86_64 amd64,$(shell uname -m)),-march=x86-64-v2,)
FAST   := -std=c23 -O3 -DNDEBUG -falign-functions=64 $(HOST)
include ../compiler.mk

sources:
	@rm -rf $(BUILD)/arm64-sources && mkdir -p $(BUILD)/arm64-sources/test
	@cp -R ../../src $(BUILD)/arm64-sources/
	@cp $(EXPORTS) $(BUILD)/arm64-sources/test/
	@sed '1,/^}/s/target_arch == .arm64/true/' ../../src/jit/jit.chibi > $(BUILD)/arm64-sources/src/jit/jit.chibi

run: sources
	@mkdir -p $(BUILD) $(CORPUS)
	@$(MAKE) -s -C ../.. build/chibi
	@$(CHIBI) run $(SCRIPTS)/generate-bodies.chibi 200 100 $(CORPUS)
	@$(MAKE) -s -C ../.. build/chibi0 build/kinds.h
	@$(CHIBI0) c --release-fast -o $(BUILD)/lib-arm64-fast.c $(BUILD)/arm64-sources/test/exports.chibi
	@$(CC) $(FAST) $(LIB) -c -o $(BUILD)/lib-arm64-fast.o $(BUILD)/lib-arm64-fast.c
	@$(CC) $(FAST) -flto -Wall -Wextra -Werror -DCHIBI_JIT_ARM64 -o $(BUILD)/arm64-backend bench.c $(BUILD)/lib-arm64-fast.o $(C_ONLY) -lm
	@$(BUILD)/arm64-backend $(CORPUS)/*.chibi

real: sources
	@mkdir -p $(BUILD)
	@$(MAKE) -s -C ../.. build/chibi0 build/kinds.h
	@$(CHIBI0) c --release-fast -o $(BUILD)/lib-arm64-fast.c $(BUILD)/arm64-sources/test/exports.chibi
	@$(CC) $(FAST) $(LIB) -c -o $(BUILD)/lib-arm64-fast.o $(BUILD)/lib-arm64-fast.c
	@$(CC) $(FAST) -flto -Wall -Wextra -Werror -DCHIBI_JIT_ARM64 -rdynamic -o $(BUILD)/arm64-backend-real bench.c $(BUILD)/lib-arm64-fast.o $(C_ONLY) -lm
	@$(BUILD)/arm64-backend-real ../../src/main.chibi

output:
	@mkdir -p $(BUILD)
	@sed 's/REF_/O0_/' reference.c > $(BUILD)/reference_o0.c
	@sed 's/REF_/O2_/' reference.c > $(BUILD)/reference_o2.c
	@$(CC) -O0 -c $(BUILD)/reference_o0.c -o $(BUILD)/reference_o0.o
	@$(CC) -O2 -c $(BUILD)/reference_o2.c -o $(BUILD)/reference_o2.o
	@$(MAKE) -s -C ../.. build/chibi0 build/kinds.h
	@$(CHIBI0) c -o $(BUILD)/lib-host.c $(EXPORTS)
	@$(CC) -std=c23 -O2 $(HOST) $(LIB) -c -o $(BUILD)/lib-host.o $(BUILD)/lib-host.c
	@$(CC) -std=c23 -O2 -DNDEBUG $(HOST) -o $(BUILD)/arm64-output output.c $(BUILD)/reference_o0.o $(BUILD)/reference_o2.o $(BUILD)/lib-host.o $(C_ONLY) -lm
	@$(BUILD)/arm64-output

codehash: sources
	@mkdir -p $(BUILD) $(CORPUS)
	@$(MAKE) -s -C ../.. build/chibi
	@$(CHIBI) run $(SCRIPTS)/generate-bodies.chibi 200 100 $(CORPUS)
	@python3 extract.py $(BUILD)/extracted.bin ../../test/jit_test.c ../../test/c_source_test.c ../../test/driver_test.c
	@$(MAKE) -s -C ../.. build/chibi0 build/kinds.h
	@$(CHIBI0) c -o $(BUILD)/lib-arm64.c $(BUILD)/arm64-sources/test/exports.chibi
	@clang -std=c23 -O2 $(LIB) -c -o $(BUILD)/lib-arm64.o $(BUILD)/lib-arm64.c
	@clang -std=c23 -w -O2 -DCHIBI_JIT_ARM64 -o $(BUILD)/codehash codehash.c $(BUILD)/lib-arm64.o $(C_ONLY) ../../test/backend_programs.c ../../test/random/program.c ../../test/random/code.c -lm
	@setarch -R $(BUILD)/codehash 3000 $(BUILD)/extracted.bin $(CORPUS)/*.chibi > $(BUILD)/codehash.txt
	@echo "codehash: $(BUILD)/codehash.txt"

.PHONY: sources run real output codehash
