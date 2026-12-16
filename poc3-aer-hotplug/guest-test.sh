#!/bin/sh
# POC 3 guest side: error recovery and hot-plug of the vaccel device.
# The host runner (run_test.py) watches for "LAB:" markers on the console
# and performs the QMP actions (device_del / device_add) at the right time.
fail=0
pass() { echo "[PASS] $*"; }
bad()  { echo "[FAIL] $*"; fail=1; }

bdf()  { d=$(grep -l 0xacc1 /sys/bus/pci/devices/*/device 2>/dev/null | head -1); [ -n "$d" ] && basename $(dirname $d); }
attr() { cat /sys/bus/pci/devices/$BDF/$1 2>/dev/null; }

insmod /lab/vaccel_drv.ko || exit 1
BDF=$(bdf)
echo "vaccel at $BDF"
/lab/vaccel_tool submit-nop >/dev/null && pass "device works before any fault" || bad "baseline"

# ---------------------------------------------------------------- 1. hang
echo "=== 1. device hang -> driver timeout -> engine reset ==="
/lab/vaccel_tool inject 1
/lab/vaccel_tool submit-nop && bad "hung device completed a job?!" || pass "job on hung device timed out"
[ "$(attr recoveries)" = 1 ] && pass "driver performed 1 recovery" || bad "recoveries=$(attr recoveries)"
/lab/vaccel_tool submit-nop >/dev/null && pass "device works after recovery" || bad "after hang"

# ---------------------------------------------------------------- 2. correctable
echo "=== 2. AER correctable error (Bad TLP) ==="
/lab/vaccel_tool inject 2
sleep 1
dmesg | grep -i "aer" | grep -i "correct" | tail -3
grep -q "BadTLP 1" /sys/bus/pci/devices/$BDF/aer_dev_correctable && pass "aer_dev_correctable counts BadTLP=1" || { bad "BadTLP not counted"; cat /sys/bus/pci/devices/$BDF/aer_dev_correctable; }
[ "$(attr aer_events)" = 0 ] && pass "correctable error did not disturb the driver" || bad "aer_events=$(attr aer_events)"

# ---------------------------------------------------------------- 3. non-fatal
echo "=== 3. AER uncorrectable NON-fatal (Completer Abort) ==="
/lab/vaccel_tool inject 3
sleep 2
dmesg | grep -E "AER|vaccel" | tail -6
[ "$(attr aer_events)" = 1 ] && pass "driver error_detected called once" || bad "aer_events=$(attr aer_events)"
grep -q "CmpltAbrt 1" /sys/bus/pci/devices/$BDF/aer_dev_nonfatal && pass "aer_dev_nonfatal counts CmpltAbrt=1" || bad "CmpltAbrt not counted"
/lab/vaccel_tool submit-nop >/dev/null && pass "device works after non-fatal recovery" || bad "after non-fatal"

# ---------------------------------------------------------------- 4. fatal
echo "=== 4. AER uncorrectable FATAL (Malformed TLP) -> link reset ==="
R0=$(attr recoveries)
/lab/vaccel_tool inject 4
sleep 3
dmesg | grep -E "AER|vaccel|reset" | tail -8
[ "$(attr aer_events)" = 2 ] && pass "driver error_detected called for fatal error" || bad "aer_events=$(attr aer_events)"
[ "$(attr recoveries)" -gt "$R0" ] && pass "driver re-initialised after slot reset" || bad "no re-init"
/lab/vaccel_tool submit-nop >/dev/null && pass "device works after fatal recovery" || bad "after fatal"

# ---------------------------------------------------------------- 5. FLR
echo "=== 5. Function Level Reset via sysfs ==="
echo "reset methods: $(attr reset_method)"
R0=$(attr recoveries)
echo 1 > /sys/bus/pci/devices/$BDF/reset && pass "FLR issued" || bad "FLR write failed"
[ "$(attr recoveries)" -gt "$R0" ] && pass "reset_prepare/reset_done re-initialised the device" || bad "no FLR re-init"
/lab/vaccel_tool submit-nop >/dev/null && pass "device works after FLR" || bad "after FLR"
/lab/vaccel_tool selftest >/tmp/st.log && pass "full selftest after all faults" || { bad "selftest"; cat /tmp/st.log; }

# ---------------------------------------------------------------- 6. hot-unplug
echo "=== 6. hot-unplug while a process holds the device open ==="
/lab/vaccel_tool hold 12 > /tmp/hold.log 2>&1 &
HOLD=$!
sleep 1
echo "LAB:REQUEST_UNPLUG"
i=0; while [ -e /sys/bus/pci/devices/$BDF ] && [ $i -lt 40 ]; do sleep 1; i=$((i+1)); done
[ ! -e /sys/bus/pci/devices/$BDF ] && pass "device removed after ${i}s (pciehp)" || bad "device still present"
[ ! -e /dev/vaccel0 ] && pass "/dev/vaccel0 is gone" || bad "/dev/vaccel0 still there"
wait $HOLD
cat /tmp/hold.log
grep -q "No such device" /tmp/hold.log && pass "open file gets -ENODEV, kernel did not crash" || bad "hold result"

# ---------------------------------------------------------------- 7. hot-plug
echo "=== 7. hot-plug a new device ==="
echo "LAB:REQUEST_PLUG"
i=0; while [ -z "$(bdf)" ] && [ $i -lt 40 ]; do sleep 1; i=$((i+1)); done
BDF=$(bdf)
[ -n "$BDF" ] && pass "device appeared at $BDF after ${i}s" || bad "device did not appear"
i=0; while [ ! -e /dev/vaccel0 ] && [ ! -e /dev/vaccel1 ] && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done
DEV=$(ls /dev/vaccel* 2>/dev/null | head -1)
echo "driver bound, node $DEV"
/lab/vaccel_tool -d $DEV selftest >/tmp/st.log && pass "selftest on hot-plugged device" || { bad "selftest after plug"; cat /tmp/st.log; }

dmesg | grep -iE "pciehp|vaccel" | tail -8
[ $fail = 0 ] && echo "POC3 ALL TESTS PASSED" || echo "POC3 TESTS FAILED"
