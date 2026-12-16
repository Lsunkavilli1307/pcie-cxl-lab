# Phase 0: build the edu driver + test, boot QEMU with an edu device, run the test.
LAB   := $(abspath ..)
OUT   := $(LAB)/out/poc0
CC    ?= gcc

.PHONY: all driver user test shell clean
all: driver user

driver:
	$(MAKE) -C driver

user: $(OUT)/payload/edu_test
$(OUT)/payload/edu_test: user/edu_test.c driver/edu_uapi.h
	mkdir -p $(OUT)/payload
	$(CC) -O2 -Wall -static -o $@ $<

$(OUT)/initramfs.cpio.gz: driver user guest-test.sh
	cp driver/edu_drv.ko guest-test.sh $(OUT)/payload/
	$(LAB)/tools/mk-initramfs.sh $@ $(OUT)/payload

# Boot, run the test, power off. Exit code = test result.
test: $(OUT)/initramfs.cpio.gz
	$(LAB)/tools/run-guest.sh -i $< -r /lab/guest-test.sh -- -device edu | tee $(OUT)/test.log
	grep -q "EDU TEST PASSED" $(OUT)/test.log

# Interactive shell in the guest with the edu device present.
shell: $(OUT)/initramfs.cpio.gz
	$(LAB)/tools/run-guest.sh -i $< -- -device edu

clean:
	$(MAKE) -C driver clean
	rm -rf $(OUT)
