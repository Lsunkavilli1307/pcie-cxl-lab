# POC 4: CXL 2.0 Type-3 memory: switched topology, interleaved region,
# mailbox tool, device-DAX test, poison, onlining as a NUMA node.
#
#   make test    boot q35 with CXL enabled and run guest-test.sh
#   make shell   same machine, interactive
LAB  := $(abspath ..)
OUT  := $(LAB)/out/poc4
PAY  := $(OUT)/payload
CC   ?= gcc
MODS := cxl_acpi cxl_pci cxl_port cxl_mem dax_cxl device_dax kmem

# host bridge cxl.1 -> root port rp0 -> switch us0 -> dsp0 -> Type-3 mem0 (256 MiB)
#                                                  -> dsp1 -> Type-3 mem1 (256 MiB)
# CFMWS: a 4 GiB host physical window routed to cxl.1, 4 KiB interleave granularity
QCXL := -object memory-backend-ram,id=vmem0,share=on,size=256M \
        -object memory-backend-ram,id=vmem1,share=on,size=256M \
        -device pxb-cxl,bus_nr=12,bus=pcie.0,id=cxl.1 \
        -device cxl-rp,port=0,bus=cxl.1,id=rp0,chassis=0,slot=2 \
        -device cxl-upstream,bus=rp0,id=us0 \
        -device cxl-downstream,port=0,bus=us0,id=dsp0,chassis=0,slot=4 \
        -device cxl-type3,bus=dsp0,volatile-memdev=vmem0,id=cxl-mem0 \
        -device cxl-downstream,port=1,bus=us0,id=dsp1,chassis=0,slot=5 \
        -device cxl-type3,bus=dsp1,volatile-memdev=vmem1,id=cxl-mem1 \
        -M cxl-fmw.0.targets.0=cxl.1,cxl-fmw.0.size=4G,cxl-fmw.0.interleave-granularity=4k
# -hypervisor: Linux refuses to commit CXL regions when it sees it runs in a VM,
# because it cannot invalidate CPU caches for the new memory there (region.c).
GUEST := -M q35,cxl=on -m 2G,maxmem=8G,slots=8
QCPU  := -cpu max,-hypervisor

.PHONY: all test shell clean
all: $(PAY)/cxl_mbox $(PAY)/daxtest $(PAY)/numatest
$(PAY)/%: user/%.c
	mkdir -p $(PAY); $(CC) -O2 -Wall -static -o $@ $<

$(OUT)/initramfs.cpio.gz: all guest-test.sh cxl_topo.sh
	cp guest-test.sh cxl_topo.sh $(PAY)/
	$(LAB)/tools/mk-initramfs.sh $@ $(PAY) $(MODS)

test: $(OUT)/initramfs.cpio.gz
	$(LAB)/tools/run-guest.sh $(GUEST) -i $< -r /lab/guest-test.sh -q /tmp/poc4-qmp.sock -- $(QCPU) $(QCXL) | tee $(OUT)/test.log
	grep -q "POC4 ALL TESTS PASSED" $(OUT)/test.log

shell: $(OUT)/initramfs.cpio.gz
	$(LAB)/tools/run-guest.sh $(GUEST) -i $< -q /tmp/poc4-qmp.sock -- $(QCPU) $(QCXL)

clean:
	rm -rf $(OUT)
