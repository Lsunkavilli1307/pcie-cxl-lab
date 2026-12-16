# pcie-cxl-lab: top-level entry points.
#
#   make setup      install packages (Ubuntu 24.04) and build the lab QEMU
#   make test-all   run every POC's test suite (about 3 minutes without KVM)
#   make poc0 ... poc5   one POC's tests
.PHONY: setup qemu test-all poc0 poc1 poc2 poc3 poc4 poc5 clean

setup:
	tools/setup-ubuntu.sh
	$(MAKE) qemu

qemu:
	tools/build-qemu.sh

poc0:
	$(MAKE) -C poc0-edu-driver test
poc1:
	$(MAKE) -C poc1-vaccel test
poc2:
	$(MAKE) -C poc2-baremetal-host test
poc3:
	$(MAKE) -C poc3-aer-hotplug test
poc4:
	$(MAKE) -C poc4-cxl test
poc5:
	$(MAKE) -C poc5-retimer-fw test stm32

test-all:
	@set -e; for p in poc0 poc1 poc2 poc3 poc4 poc5; do \
	  echo "################ $$p"; $(MAKE) --no-print-directory $$p > out/$$p.log 2>&1 \
	    && echo "$$p: PASS" || { echo "$$p: FAIL (see out/$$p.log)"; exit 1; }; done

clean:
	rm -rf out
