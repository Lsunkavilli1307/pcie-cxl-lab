#!/bin/sh
# POC 4 guest side: CXL 2.0 Type-3 memory bring-up, done by hand through
# sysfs (this is exactly what `cxl create-region` from ndctl does for you).
fail=0
pass() { echo "[PASS] $*"; }
bad()  { echo "[FAIL] $*"; fail=1; }
C=/sys/bus/cxl/devices

for m in cxl_acpi cxl_pci cxl_port cxl_mem dax_cxl device_dax kmem; do modprobe $m || bad "modprobe $m"; done
sleep 1

echo "=== 1. topology discovered from ACPI CEDT + PCIe DVSECs ==="
/lab/cxl_topo.sh
n=$(ls -d $C/mem* 2>/dev/null | wc -l)
[ "$n" = 2 ] && pass "2 CXL memory devices (mem0, mem1)" || bad "found $n memdevs"

echo "=== 2. mailbox commands from user space ==="
/lab/cxl_mbox /dev/cxl/mem0 all > /tmp/mbox.log 2>&1 && pass "all mailbox commands succeeded" || bad "mailbox"
cat /tmp/mbox.log
grep -q "volatile-only capacity  256 MiB" /tmp/mbox.log && pass "Identify reports 256 MiB volatile" || bad "identify capacity"
grep -q "Inject Poison" /tmp/mbox.log && pass "CEL lists Inject Poison (0x4301)" || bad "CEL"

echo "=== 3. create a 2-way interleaved RAM region (512 MiB) ==="
ROOTD=decoder0.0
[ "$(cat $C/$ROOTD/cap_ram)" = 1 ] && pass "root decoder $ROOTD (CFMWS window) can map RAM" || bad "cap_ram"
echo "  root window: start $(cat $C/$ROOTD/start) size $(cat $C/$ROOTD/size)"
REGION=$(cat $C/$ROOTD/create_ram_region)
echo $REGION > $C/$ROOTD/create_ram_region || bad "create_ram_region"
echo 4096 > $C/$REGION/interleave_granularity
echo 2 > $C/$REGION/interleave_ways
echo $((512 << 20)) > $C/$REGION/size || bad "region size"
pass "created $REGION: ways $(cat $C/$REGION/interleave_ways), granularity $(cat $C/$REGION/interleave_granularity), size $(cat $C/$REGION/size)"

# endpoint decoder N.0 of each memdev: claim all 256 MiB of its RAM partition (DPA space)
EPS=""
for mem in mem0 mem1; do
    ep=$(basename $(ls -d $C/endpoint* | while read e; do [ "$(basename $(readlink -f $e/uport))" = $mem ] && echo $e; done))
    epd=$(ls -d $C/$ep/decoder*.0 | head -1); epd=$(basename $epd)
    echo ram > $C/$epd/mode
    echo $((256 << 20)) > $C/$epd/dpa_size || bad "dpa_size $epd"
    echo "  $mem -> $ep, decoder $epd: mode $(cat $C/$epd/mode) dpa $(cat $C/$epd/dpa_resource) size $(cat $C/$epd/dpa_size)"
    EPS="$EPS $epd"
done
set -- $EPS
# the interleave position of each endpoint must match the switch's port order;
# try (a, b), and if the kernel refuses, (b, a)
if echo $1 > $C/$REGION/target0 2>/dev/null && echo $2 > $C/$REGION/target1 2>/dev/null; then
    :
else
    echo "" > $C/$REGION/target0 2>/dev/null; echo "" > $C/$REGION/target1 2>/dev/null
    echo $2 > $C/$REGION/target0 && echo $1 > $C/$REGION/target1 || bad "attach targets"
fi
echo "  targets: $(cat $C/$REGION/target0) $(cat $C/$REGION/target1)"
echo 1 > $C/$REGION/commit && pass "region committed: HDM decoders programmed at every level" || bad "commit"
echo $REGION > /sys/bus/cxl/drivers/cxl_region/bind 2>/dev/null
echo "  region resource: $(cat $C/$REGION/resource) .. size $(cat $C/$REGION/size)"
echo "--- decoders after commit ---"
/lab/cxl_topo.sh decoders

echo "=== 4. the kernel onlined the region as system RAM: a CPU-less NUMA node ==="
sleep 1
for nd in /sys/devices/system/node/node*; do
    echo "  $(basename $nd): $(grep MemTotal $nd/meminfo | sed 's/.*MemTotal: *//'), cpus [$(cat $nd/cpulist)]"
done
NODE=$(for nd in /sys/devices/system/node/node*; do [ -z "$(cat $nd/cpulist)" ] && basename $nd; done | head -1)
[ -n "$NODE" ] && pass "CXL memory is $NODE, a memory-only NUMA node (far-memory tier)" || bad "no CPU-less node"
N=${NODE#node}
DAXDEV=$(ls /sys/bus/dax/devices/ 2>/dev/null | head -1)
echo "  dax device $DAXDEV bound to driver: $(basename $(readlink -f /sys/bus/dax/devices/$DAXDEV/driver))"
/lab/numatest $N 128 && pass "application memory bound to $NODE: every page on CXL, data verified" || bad "numatest"

echo "=== 5. poison: inject via the mailbox, read back the device's poison list ==="
mount -t tracefs nodev /sys/kernel/tracing 2>/dev/null
T=/sys/kernel/tracing
if [ -e /sys/kernel/debug/cxl/mem1/inject_poison ]; then
    echo 0x1000 > /sys/kernel/debug/cxl/mem1/inject_poison && pass "injected poison at mem1 DPA 0x1000" || bad "inject"
    echo 1 > $T/events/cxl/cxl_poison/enable
    echo > $T/trace
    echo 1 > $C/mem1/trigger_poison_list
    sleep 1
    grep cxl_poison $T/trace | sed 's/.*cxl_poison: //' | head -3
    grep cxl_poison $T/trace | grep "dpa=0x1000" | grep -q "region=$REGION" && pass "poison list: DPA 0x1000 of mem1, translated by the kernel to HPA $(grep cxl_poison $T/trace | sed 's/.*hpa=\([^ ]*\).*/\1/' | head -1) in $REGION" || bad "poison not listed"
    echo 0x1000 > /sys/kernel/debug/cxl/mem1/clear_poison && pass "poison cleared" || bad "clear"
else
    bad "debugfs inject_poison not available"
fi

echo "=== 6. take the memory back from the OS and give it to an application (device-DAX) ==="
off=0; tot=0
for b in /sys/devices/system/node/$NODE/memory[0-9]*; do
    tot=$((tot+1)); echo offline > $b/state 2>/dev/null && off=$((off+1))
done
[ $off = $tot ] && pass "offlined $off/$tot memory blocks of $NODE" || bad "offlined only $off/$tot blocks"
echo $DAXDEV > /sys/bus/dax/drivers/kmem/unbind
echo $DAXDEV > /sys/bus/dax/drivers/device_dax/bind 2>/dev/null || echo $DAXDEV > /sys/bus/dax/drivers/device_dax/new_id
sleep 1
echo "  $DAXDEV now bound to: $(basename $(readlink -f /sys/bus/dax/devices/$DAXDEV/driver))"
/lab/daxtest /dev/$DAXDEV 128 && pass "128 MiB load/store through /dev/$DAXDEV (direct mapping of the region)" || bad "daxtest"

echo "=== 7. health after all that ==="
/lab/cxl_mbox /dev/cxl/mem0 identify | head -3
[ $fail = 0 ] && echo "POC4 ALL TESTS PASSED" || echo "POC4 TESTS FAILED"
