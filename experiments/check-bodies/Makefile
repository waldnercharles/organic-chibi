ifeq ($(origin CC),default)
CC    := clang
endif
BUILD := ../../build
CORPUS := /tmp/check-bodies-corpus
include ../compiler.mk

run:
	@mkdir -p $(BUILD) $(CORPUS)
	@$(MAKE) -s -C ../.. build/chibi
	@$(CHIBI) run $(SCRIPTS)/generate-bodies.chibi 200 100 $(CORPUS)
	@$(MAKE) -s -C ../.. build/chibi0 build/entry.chibi build/kinds.chibi
	@$(CHIBI0) c --release-fast -o $(BUILD)/lib-fast.c $(ENTRY) $(LIBRARY) $($(BACKEND))
	@$(CC) -std=c23 -O3 -DNDEBUG $(LIB) -c -o $(BUILD)/lib-check-fast.o $(BUILD)/lib-fast.c
	@$(CC) -std=c23 -Wall -Wextra -Werror -O3 -flto -DNDEBUG -o $(BUILD)/check-bodies bench.c $(BUILD)/lib-check-fast.o $(C_ONLY) -lm
	@$(BUILD)/check-bodies $(CORPUS)/*.chibi

.PHONY: run
