# POC 5: retimer management firmware.
#
#   make sim        build the PC simulator (core + platform/sim)
#   make test       system tests: simulator + rtctl.py, deterministic time
#   make stm32      build bootloader + slot A/B images for the Nucleo-F091RC
#   make all        both
LAB   := $(abspath ..)
OUT   := $(LAB)/out/poc5
CORE  := core/crc32.c core/rt_core.c core/link.c core/i2c_proto.c core/boot.c core/fwupd.c
INC   := -Iinclude -Icore

.PHONY: all sim test stm32 clean
all: sim stm32

sim: $(OUT)/rt-sim
$(OUT)/rt-sim: $(CORE) platform/sim/sim_main.c include/rt_regs.h core/rt.h
	mkdir -p $(OUT)
	$(CC) -O2 -g -Wall -Wextra -Wno-unused-parameter $(INC) -o $@ $(CORE) platform/sim/sim_main.c -lm

test: sim
	python3 tests/test_system.py --sim-bin $(OUT)/rt-sim --work $(OUT)/systest

stm32:
	$(MAKE) -C platform/stm32f091 OUT=$(OUT)/stm32

clean:
	rm -rf $(OUT)
