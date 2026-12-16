# POC 2: bare-metal PCIe host stack for AArch64 on QEMU "virt".
#
#   make          build out/poc2/bm-pcie.elf
#   make test     run it in QEMU with a root port + switch topology
#   make run      same, interactive (Ctrl-A X to quit)
LAB    := $(abspath ..)
OUT    := $(LAB)/out/poc2
CROSS  ?= aarch64-linux-gnu-
CC     := $(CROSS)gcc
QEMU   ?= $(LAB)/ext/qemu/b/qemu-system-aarch64

CFLAGS := -mcpu=cortex-a53 -mstrict-align -mgeneral-regs-only -ffreestanding \
          -fno-builtin -fno-stack-protector -nostdlib -O2 -g -Wall -Wextra \
          -Wno-unused-parameter -Iinclude -I$(LAB)/poc1-vaccel/include
SRCS   := src/start.S src/lib.c src/gic.c src/pci.c src/main.c
ELF    := $(OUT)/bm-pcie.elf

# Topology:
#   00:00.0 host bridge
#   00:01.0 root port rp1 -> vaccel
#   00:02.0 root port rp2 -> switch upstream port -> downstream dn1 -> edu
#                                                 -> downstream dn2 (empty slot)
QARGS := -M virt,highmem=off,gic-version=2 -cpu cortex-a53 -m 256M -nographic -nic none \
         -semihosting-config enable=on,target=native -kernel $(ELF) \
         -device pcie-root-port,id=rp1,chassis=1,slot=1 -device vaccel,bus=rp1 \
         -device pcie-root-port,id=rp2,chassis=2,slot=2 \
         -device x3130-upstream,id=up1,bus=rp2 \
         -device xio3130-downstream,id=dn1,bus=up1,chassis=3,slot=0 \
         -device xio3130-downstream,id=dn2,bus=up1,chassis=4,slot=1 \
         -device edu,bus=dn1

.PHONY: all test run clean
all: $(ELF)
$(ELF): $(SRCS) src/link.ld include/*.h $(LAB)/poc1-vaccel/include/vaccel_hw.h
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -T src/link.ld -Wl,--no-warn-rwx-segments -o $@ $(SRCS) -lgcc
	$(CROSS)size $@

test: $(ELF)
	timeout 60 $(QEMU) $(QARGS) | tee $(OUT)/test.log; \
	grep -q "POC2 ALL TESTS PASSED" $(OUT)/test.log

run: $(ELF)
	$(QEMU) $(QARGS)

clean:
	rm -rf $(OUT)
