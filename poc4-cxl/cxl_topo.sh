#!/bin/sh
# cxl_topo.sh - print the CXL object tree from sysfs (a tiny `cxl list -vvv`).
#   cxl_topo.sh            ports, memdevs, decoders
#   cxl_topo.sh decoders   only the HDM decoders
C=/sys/bus/cxl/devices
show_decoder() {
    d=$C/$1
    printf "  %-12s" "$1"
    [ -e $d/start ] && printf " hpa %s+%s" "$(cat $d/start)" "$(cat $d/size)"
    [ -e $d/interleave_ways ] && printf " ways %s gran %s" "$(cat $d/interleave_ways)" "$(cat $d/interleave_granularity 2>/dev/null)"
    [ -e $d/target_list ] && printf " targets [%s]" "$(cat $d/target_list)"
    [ -e $d/mode ] && printf " mode %s dpa %s+%s" "$(cat $d/mode)" "$(cat $d/dpa_resource 2>/dev/null)" "$(cat $d/dpa_size)"
    [ -e $d/region ] && [ -n "$(cat $d/region 2>/dev/null)" ] && printf " region %s" "$(cat $d/region)"
    echo
}
if [ "$1" != decoders ]; then
    echo "root / ports / endpoints:"
    for p in $C/root* $C/port* $C/endpoint*; do
        [ -e $p ] || continue
        up=$(basename $(readlink -f $p/uport 2>/dev/null) 2>/dev/null)
        echo "  $(basename $p): uport $up, decoders: $(ls -d $p/decoder* 2>/dev/null | xargs -n1 basename | tr '\n' ' ')"
    done
    echo "memdevs:"
    for m in $C/mem*; do
        echo "  $(basename $m): ram $(cat $m/ram/size), pmem $(cat $m/pmem/size), fw $(cat $m/firmware_version), serial $(cat $m/serial), pci $(basename $(readlink -f $m/..))"
    done
fi
echo "decoders (hpa = host physical address window, dpa = device physical address):"
for d in $C/decoder*; do show_decoder $(basename $d); done
