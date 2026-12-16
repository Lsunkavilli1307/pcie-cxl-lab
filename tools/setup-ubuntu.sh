#!/bin/sh
# Packages for every POC on Ubuntu 24.04 (x86_64). Run with sudo rights.
#  - guest kernel + headers: the lab boots the Ubuntu generic kernel inside QEMU
#    and builds the drivers against its headers (no kernel compile needed)
#  - busybox-static: the guest's whole userspace
#  - cross compilers: aarch64 (POC 2 bare metal) and arm-none-eabi (POC 5 STM32)
set -e
sudo apt-get update
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y \
  build-essential git python3 python3-venv python3-distlib ninja-build meson pkg-config \
  libglib2.0-dev libpixman-1-dev libslirp-dev libfdt-dev flex bison zstd cpio \
  busybox-static linux-image-generic linux-headers-generic \
  gcc-aarch64-linux-gnu gcc-arm-none-eabi libnewlib-arm-none-eabi binutils-arm-none-eabi \
  qemu-system-x86 stlink-tools i2c-tools
echo "done. Next: make qemu   (builds QEMU 9.2 with the vaccel device, ~20-30 min)"
