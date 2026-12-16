#!/bin/sh
# Runs inside the guest (/lab). Loads the driver and runs the checks.
echo "--- PCI devices (vendor:device class) ---"
for d in /sys/bus/pci/devices/*; do
    echo "$(basename $d)  $(cat $d/vendor):$(cat $d/device)  class $(cat $d/class)"
done
EDU=$(grep -l 0x11e8 /sys/bus/pci/devices/*/device | head -1 | xargs dirname)
echo "--- edu is at $(basename $EDU); its resources (start end flags) ---"
head -3 $EDU/resource
echo "--- first 64 bytes of its config space ---"
hexdump -C $EDU/config | head -4
insmod /lab/edu_drv.ko || exit 1
dmesg | grep -E "edu(_drv)?[: ]" | tail -4
/lab/edu_test
