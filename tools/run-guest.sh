#!/usr/bin/env bash
# Boot the lab Linux guest (q35, x86_64) in QEMU with extra device arguments.
#
#   tools/run-guest.sh -i initramfs.cpio.gz [-r /lab/test.sh] [-m 1G] [-q qmp.sock] -- <extra qemu args>
#
#   -i  initramfs built by tools/mk-initramfs.sh
#   -r  script inside the guest to run, then power off (omit for a shell)
#   -q  also open a QMP socket (used by POC 3/4 to inject errors, hotplug, etc.)
#   -M  machine options (default: q35)
#
# Uses the QEMU built by tools/build-qemu.sh, because the stock distro QEMU
# does not contain the vaccel device.
set -euo pipefail

LAB="$(cd "$(dirname "$0")/.." && pwd)"
QEMU="${QEMU:-$LAB/ext/qemu/b/qemu-system-x86_64}"
KVER="${KVER:-$(ls /lib/modules | sort -V | tail -1)}"
KERNEL="${KERNEL:-/boot/vmlinuz-$KVER}"
INITRD=""; RUN=""; MEM="1G"; QMP=""; MACH="q35"; APPEND_EXTRA="${APPEND_EXTRA:-}"

while [ $# -gt 0 ]; do
    case "$1" in
        -i) INITRD="$2"; shift 2 ;;
        -r) RUN="$2"; shift 2 ;;
        -m) MEM="$2"; shift 2 ;;
        -q) QMP="$2"; shift 2 ;;
        -M) MACH="$2"; shift 2 ;;
        --) shift; break ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
[ -n "$INITRD" ] || { echo "need -i initramfs" >&2; exit 2; }

APPEND="console=ttyS0 panic=-1 quiet loglevel=4 $APPEND_EXTRA"
[ -n "$RUN" ] && APPEND="$APPEND lab.run=$RUN"

ARGS=(-M "$MACH" -m "$MEM" -smp 2 -nographic -no-reboot
      -kernel "$KERNEL" -initrd "$INITRD" -append "$APPEND")
[ -n "$QMP" ] && ARGS+=(-qmp "unix:$QMP,server=on,wait=off")
[ -e /dev/kvm ] && [ -w /dev/kvm ] && ARGS+=(-enable-kvm -cpu host)

exec "$QEMU" "${ARGS[@]}" "$@"
