#!/usr/bin/env bash
# Build a tiny initramfs for the QEMU guest: static busybox + our payload.
#
#   tools/mk-initramfs.sh OUT.cpio.gz PAYLOAD_DIR [kernel-module-name ...]
#
# PAYLOAD_DIR is copied to /lab inside the guest (drivers, test programs,
# test scripts). Named in-tree kernel modules (e.g. cxl_pci) are copied,
# with their dependencies, decompressed, into /lib/modules/<kver>/ and a
# matching modules.dep is generated so `modprobe <name>` works in the guest.
#
# The guest's /init runs the script given by `lab.run=` on the kernel
# command line and then powers off; without it, you get a shell.
set -euo pipefail

OUT="$1"; PAYLOAD="$2"; shift 2
KVER="${KVER:-$(ls /lib/modules | sort -V | tail -1)}"
MODDIR="/lib/modules/$KVER"
BUSYBOX="${BUSYBOX:-$(command -v busybox)}"

ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT

mkdir -p "$ROOT"/{bin,sbin,etc,proc,sys,dev,tmp,lab,root,mnt} "$ROOT/lib/modules/$KVER"
cp "$BUSYBOX" "$ROOT/bin/busybox"
for app in $("$BUSYBOX" --list); do
    [ "$app" = busybox ] || ln -sf busybox "$ROOT/bin/$app"
done
[ -d "$PAYLOAD" ] && cp -a "$PAYLOAD"/. "$ROOT/lab/"

# ---- in-tree modules + dependencies --------------------------------------
declare -A seen
add_mod() {
    local name="$1" path deps
    path=$(modinfo -k "$KVER" -n "$name" 2>/dev/null) || { echo "warn: no module $name" >&2; return; }
    [ "$path" = "(builtin)" ] && return
    [ -n "${seen[$path]:-}" ] && return
    seen[$path]=1
    deps=$(modinfo -k "$KVER" -F depends "$name" | tr ',' ' ')
    for d in $deps; do add_mod "$d"; done
    local rel="${path#$MODDIR/}"; rel="${rel%.zst}"
    mkdir -p "$ROOT/lib/modules/$KVER/$(dirname "$rel")"
    case "$path" in
        *.zst) zstd -q -d -f "$path" -o "$ROOT/lib/modules/$KVER/$rel" ;;
        *)     cp "$path" "$ROOT/lib/modules/$KVER/$rel" ;;
    esac
}
for m in "$@"; do add_mod "$m"; done
if [ $# -gt 0 ]; then
    cp "$MODDIR"/modules.{order,builtin,builtin.modinfo} "$ROOT/lib/modules/$KVER/" 2>/dev/null || true
    depmod -b "$ROOT" "$KVER"
fi

# ---- /init ----------------------------------------------------------------
cat > "$ROOT/init" <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null
mount -t tmpfs tmpfs /tmp
echo 8 > /proc/sys/kernel/printk 2>/dev/null
export PATH=/bin:/sbin:/lab
cd /lab
RUN=$(sed -n 's/.*lab\.run=\([^ ]*\).*/\1/p' /proc/cmdline)
if [ -n "$RUN" ]; then
    echo "=== lab: running $RUN ==="
    sh "$RUN"
    echo "=== lab: exit status $? ==="
    poweroff -f
fi
echo "lab guest ready - payload is in /lab"
exec setsid cttyhack sh
EOF
chmod +x "$ROOT/init"

(cd "$ROOT" && find . | cpio -o -H newc --quiet | gzip -1) > "$OUT"
echo "[mk-initramfs] $OUT ($(du -h "$OUT" | cut -f1)), kernel $KVER"
