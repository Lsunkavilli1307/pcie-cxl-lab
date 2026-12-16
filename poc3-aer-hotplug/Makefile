# POC 3: AER error recovery, FLR and PCIe native hot-plug, using the POC 1
# device and driver. The host runner drives hot-plug through QMP.
#
#   make test     boot, run guest-test.sh, perform unplug/plug via QMP
LAB  := $(abspath ..)
OUT  := $(LAB)/out/poc3
PAY  := $(OUT)/payload

.PHONY: test payload clean
payload:
	$(MAKE) -C $(LAB)/poc1-vaccel all
	mkdir -p $(PAY)
	cp $(LAB)/poc1-vaccel/driver/vaccel_drv.ko $(LAB)/out/poc1/payload/vaccel_tool \
	   $(LAB)/out/poc1/payload/pcicfg guest-test.sh $(PAY)/
	$(LAB)/tools/mk-initramfs.sh $(OUT)/initramfs.cpio.gz $(PAY)

test: payload
	./run_test.py $(OUT)/initramfs.cpio.gz --log $(OUT)/test.log

clean:
	rm -rf $(OUT)
