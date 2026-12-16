#!/bin/sh
# POC 1 test, runs inside the guest. Exercises MSI-X and INTx modes.
fail=0
BDF=$(basename $(dirname $(grep -l 0xacc1 /sys/bus/pci/devices/*/device)))
echo "=== vaccel found at $BDF; config space decoded by pcicfg ==="
/lab/pcicfg $BDF
RP=$(basename $(readlink -f /sys/bus/pci/devices/$BDF/..))
echo "=== its upstream root port $RP ==="
/lab/pcicfg $RP | head -4

echo "=== MSI-X mode ==="
insmod /lab/vaccel_drv.ko || exit 1
dmesg | grep "vaccel0:" | tail -1
/lab/vaccel_tool info
/lab/vaccel_tool selftest || fail=1
/lab/vaccel_tool bench
echo "=== MSI-X table after driver load ==="
/lab/pcicfg $BDF | grep MSI-X
grep vaccel /proc/interrupts

echo "=== INTx mode (force_intx=1) ==="
rmmod vaccel_drv
insmod /lab/vaccel_drv.ko force_intx=1 || exit 1
/lab/vaccel_tool selftest || fail=1
grep vaccel /proc/interrupts
rmmod vaccel_drv
[ $fail = 0 ] && echo "POC1 ALL TESTS PASSED" || echo "POC1 TESTS FAILED"
