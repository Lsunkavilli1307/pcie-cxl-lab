#!/usr/bin/env bash
# Fetch QEMU, add the vaccel device to it, and build qemu-system-x86_64 and
# qemu-system-aarch64 into ext/qemu/b.
#
#   tools/build-qemu.sh            # clone (once), integrate, build
#   tools/build-qemu.sh --integrate-only
#
# Re-run after editing poc1-vaccel/qemu/vaccel.c: only the changed file rebuilds.
set -euo pipefail

LAB="$(cd "$(dirname "$0")/.." && pwd)"
EXT="${EXT:-$LAB/ext}"
QEMU_TAG="${QEMU_TAG:-v9.2.0}"
QSRC="$EXT/qemu"
QBLD="$QSRC/b"

mkdir -p "$EXT"
if [ ! -d "$QSRC/.git" ]; then
    git clone --depth 1 --branch "$QEMU_TAG" https://github.com/qemu/qemu.git "$QSRC"
    # QEMU's meson subprojects point at gitlab; GitHub hosts mirrors of them.
    sed -i 's#https://gitlab.com/qemu-project/#https://github.com/qemu/#' "$QSRC"/subprojects/*.wrap
fi

# ---- integrate vaccel into hw/misc ---------------------------------------
cp "$LAB/poc1-vaccel/qemu/vaccel.c"          "$QSRC/hw/misc/vaccel.c"
cp "$LAB/poc1-vaccel/include/vaccel_hw.h"    "$QSRC/hw/misc/vaccel_hw.h"
grep -q "CONFIG_VACCEL" "$QSRC/hw/misc/meson.build" ||
    echo "system_ss.add(when: 'CONFIG_VACCEL', if_true: files('vaccel.c'))" >> "$QSRC/hw/misc/meson.build"
grep -q "config VACCEL" "$QSRC/hw/misc/Kconfig" || cat >> "$QSRC/hw/misc/Kconfig" <<'EOF'

config VACCEL
    bool
    default y if PCI_DEVICES
    depends on PCI && MSI_NONBROKEN
EOF
echo "[build-qemu] vaccel integrated into $QSRC/hw/misc"
[ "${1:-}" = "--integrate-only" ] && exit 0

# ---- configure + build ----------------------------------------------------
if [ ! -f "$QBLD/build.ninja" ]; then
    mkdir -p "$QBLD"
    (cd "$QBLD" && ../configure --target-list=x86_64-softmmu,aarch64-softmmu \
        --disable-docs --disable-werror --enable-slirp --enable-fdt=system \
        --disable-gtk --disable-sdl --disable-vnc --disable-spice \
        --disable-opengl --disable-xen --disable-rust)
fi
ninja -C "$QBLD" qemu-system-x86_64 qemu-system-aarch64
echo "[build-qemu] done: $QBLD/qemu-system-x86_64, $QBLD/qemu-system-aarch64"
