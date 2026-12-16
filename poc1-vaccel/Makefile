# POC 1: vaccel virtual PCIe accelerator - QEMU device + Linux driver + tools.
#
#   make            build driver and user tools
#   make test       boot QEMU with a vaccel device and run tests/guest-test.sh
#   make shell      same guest, interactive shell (/lab has everything)
#
# Requires the lab QEMU (tools/build-qemu.sh) because vaccel is our own device.
LAB   := $(abspath ..)
OUT   := $(LAB)/out/poc1
PAY   := $(OUT)/payload
CC    ?= gcc
UCFLAGS := -O2 -Wall -static -Iinclude

# one PCIe root port with vaccel behind it (q35 machine)
QDEV := -device pcie-root-port,id=rp1,chassis=1,slot=1 -device vaccel,id=acc0,bus=rp1,devmem_mb=16

.PHONY: all driver user test shell clean
all: driver user

driver:
	$(MAKE) -C driver

user: $(PAY)/vaccel_tool $(PAY)/pcicfg
$(PAY)/vaccel_tool: user/vaccel_tool.c include/vaccel_hw.h include/vaccel_uapi.h
	mkdir -p $(PAY); $(CC) $(UCFLAGS) -o $@ $<
$(PAY)/pcicfg: user/pcicfg.c
	mkdir -p $(PAY); $(CC) $(UCFLAGS) -o $@ $<

$(OUT)/initramfs.cpio.gz: driver user tests/guest-test.sh
	cp driver/vaccel_drv.ko tests/guest-test.sh $(PAY)/
	$(LAB)/tools/mk-initramfs.sh $@ $(PAY)

test: $(OUT)/initramfs.cpio.gz
	$(LAB)/tools/run-guest.sh -i $< -r /lab/guest-test.sh -- $(QDEV) | tee $(OUT)/test.log
	grep -q "POC1 ALL TESTS PASSED" $(OUT)/test.log

shell: $(OUT)/initramfs.cpio.gz
	$(LAB)/tools/run-guest.sh -i $< -- $(QDEV)

clean:
	$(MAKE) -C driver clean
	rm -rf $(OUT)
