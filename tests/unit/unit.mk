# Host unit tests of exs code (make verify-unit, from the top directory).
#
# The exs sources under test are compiled for the host with exs's own headers
# and coverage instrumentation, then every symbol in them is renamed to
# exs_<name> (kexs_<name> for kernel code) so they can't mix with the host's
# C library. The tests (tests/unit/test_*.c) call them by those names.
# Results: $(OUT)/results.json; coverage: $(OUT)/coverage/.

OUT     ?= build/verify/unit
CC      := clang
OBJCOPY := $(firstword $(shell command -v llvm-objcopy llvm-objcopy-18 objcopy 2>/dev/null))
NM      := $(firstword $(shell command -v llvm-nm llvm-nm-18 nm 2>/dev/null))

COV     := -fprofile-instr-generate -fcoverage-mapping -fcoverage-mcdc -mllvm -enable-value-profiling=false
WARN    := -Wall -Wextra -Wno-unused-parameter
# exs code: built the way the exs build does, but for the host
LIBC_UT := -std=gnu11 -O1 -g $(WARN) -ffreestanding -fno-builtin -fno-stack-protector -nostdlibinc \
           -isystem libc/include $(COV)
KERN_UT := -std=gnu11 -O1 -g $(WARN) -ffreestanding -fno-builtin -fno-stack-protector -I include -I kernel $(COV)
TEST_CF := -std=gnu11 -O0 -g $(WARN) -Wno-unused-function -I tests/unit -I cov -I $(OUT) -I desktop/exsd -I ui/include

# the units under test
LIBC_UNITS := libc/src/string.c libc/src/stdlib.c libc/src/printf.c libc/src/scanf.c \
              libc/src/malloc.c libc/src/math.c libc/src/time.c
PKG_UNITS  := user/pkg/sha256.c user/pkg/inflate.c user/pkg/tar.c user/pkg/deflate.c user/pkg/pack.c
KERN_UNITS := kernel/lib/lib.c kernel/net/netconf.c kernel/arch/acpi_s5.c kernel/arch/acpi_i2c.c
DESK_UNITS := desktop/exsd/layout.c desktop/exsd/launcher.c desktop/exsd/settings.c desktop/exsd/image.c
UI_UNITS   := ui/src/css.c

EXS_OBJS  := $(patsubst %.c,$(OUT)/obj/%.o,$(LIBC_UNITS) $(PKG_UNITS) $(DESK_UNITS) $(UI_UNITS))
KERN_OBJS := $(patsubst %.c,$(OUT)/obj/%.o,$(KERN_UNITS))
TESTS     := $(wildcard tests/unit/test_*.c)
TEST_OBJS := $(patsubst %.c,$(OUT)/obj/%.o,$(TESTS) tests/unit/check.c tests/unit/stubs.c tests/unit/covdump.c) \
             $(OUT)/obj/cov/covprof.o
RUNNER    := $(OUT)/unit-tests

.PHONY: all
all: $(OUT)/results.json

$(OUT)/obj/libc/%.o: libc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_UT) -c $< -o $@

$(OUT)/obj/user/pkg/%.o: user/pkg/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_UT) -c $< -o $@

$(OUT)/obj/desktop/%.o: desktop/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_UT) -I ui/include -I ui/fonts -c $< -o $@

$(OUT)/obj/ui/%.o: ui/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_UT) -I ui/include -c $< -o $@

$(OUT)/obj/kernel/%.o: kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KERN_UT) -c $< -o $@

$(OUT)/vectors.h: tests/unit/gen_vectors.py
	@mkdir -p $(OUT)
	python3 tests/unit/gen_vectors.py $@

$(OUT)/image_vectors.h: tests/unit/gen_image_vectors.py
	@mkdir -p $(OUT)
	python3 tests/unit/gen_image_vectors.py $@

$(OUT)/obj/tests/%.o: tests/%.c tests/unit/check.h tests/unit/exs.h $(OUT)/vectors.h $(OUT)/image_vectors.h
	@mkdir -p $(dir $@)
	$(CC) $(TEST_CF) -c $< -o $@

$(OUT)/obj/cov/%.o: cov/%.c cov/covprof.h
	@mkdir -p $(dir $@)
	$(CC) $(TEST_CF) -O1 -c $< -o $@

# exs_<name> for every function and variable the units define or use, except
# the compiler's coverage symbols
$(OUT)/exs.syms: $(EXS_OBJS)
	$(NM) $^ | awk 'NF>=2 {print $$NF}' | grep -v -E '^(__llvm|__prof|__covrec|\.)' | sort -u \
	    | awk '{print $$1" exs_"$$1}' > $@
$(OUT)/kexs.syms: $(KERN_OBJS)
	$(NM) $^ | awk 'NF>=2 {print $$NF}' | grep -v -E '^(__llvm|__prof|__covrec|\.)' | sort -u \
	    | awk '{print $$1" kexs_"$$1}' > $@

$(OUT)/units.o: $(EXS_OBJS) $(KERN_OBJS) $(OUT)/exs.syms $(OUT)/kexs.syms
	rm -rf $(OUT)/renamed && mkdir -p $(OUT)/renamed
	for o in $(EXS_OBJS); do $(OBJCOPY) --redefine-syms=$(OUT)/exs.syms $$o $(OUT)/renamed/$$(echo $$o | tr / _); done
	for o in $(KERN_OBJS); do $(OBJCOPY) --redefine-syms=$(OUT)/kexs.syms $$o $(OUT)/renamed/$$(echo $$o | tr / _); done
	ld.lld -r -o $@ $(OUT)/renamed/*.o

$(RUNNER): $(OUT)/units.o $(TEST_OBJS)
	$(CC) -fuse-ld=lld -o $@ $^ -lm

# The runner writes unit.profraw itself (cov/covprof.c), so no compiler-rt is needed.
$(OUT)/results.json: $(RUNNER)
	rm -f $(OUT)/unit.profraw
	cd $(OUT) && ./unit-tests results.json.tmp; echo $$? > exit-code
	mv $(OUT)/results.json.tmp $@
	llvm-profdata merge -o $(OUT)/unit.profdata $(OUT)/unit.profraw 2>/dev/null || llvm-profdata-18 merge -o $(OUT)/unit.profdata $(OUT)/unit.profraw
	python3 tools/covreport.py --profdata $(OUT)/unit.profdata --object $(RUNNER) --out $(OUT)/coverage
	@test "$$(cat $(OUT)/exit-code)" = 0 || { echo "unit tests failed"; exit 1; }
