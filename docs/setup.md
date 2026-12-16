# Setup and troubleshooting

## Machine
Ubuntu 24.04 x86_64 (a VM is fine), 4+ GB RAM, ~15 GB disk. KVM is optional: tests use
TCG emulation when `/dev/kvm` is not available (everything in this repo was verified that way).

## Install
```sh
tools/setup-ubuntu.sh       # apt packages, including linux-image-generic + headers for the guest
tools/build-qemu.sh         # clones QEMU v9.2.0 into ext/qemu, adds vaccel, builds x86_64 + aarch64
```
`build-qemu.sh` notes:
- QEMU's meson subprojects point to gitlab.com; the script rewrites them to the GitHub
  mirrors (`github.com/qemu/...`) so it works where only GitHub is reachable.
- After editing `poc1-vaccel/qemu/vaccel.c`, re-run the script: it copies the file into
  the QEMU tree and rebuilds only what changed.

## Which kernel the guest runs
`tools/run-guest.sh` boots `/boot/vmlinuz-<newest>` from `/lib/modules`, and drivers build
against `/lib/modules/<same>/build`. If your host has several kernels, pin one:
`export KVER=6.8.0-155-generic`. All tests were run with Ubuntu's 6.8.0-155-generic.

## Running things by hand
```sh
tools/mk-initramfs.sh out/my.cpio.gz some_payload_dir [kernel modules...]
tools/run-guest.sh -i out/my.cpio.gz [-r /lab/script.sh] [-q /tmp/q.sock] -- <extra QEMU args>
tools/qmp.py /tmp/q.sock hmp "info pci"
```
Inside the guest: everything you put in the payload directory is in `/lab`. Quit QEMU with `Ctrl-A X`.

## Troubleshooting
| Symptom | Cause / fix |
|---|---|
| `'vaccel' is not a valid device model name` | you are using the distro QEMU; use `ext/qemu/b/qemu-system-*` (default in the scripts) |
| driver `insmod` fails with "Invalid module format" | driver built for a different kernel than the guest boots; set `KVER` |
| POC 4: `cxl region0: Failed to synchronize CPU cache state` | the guest sees a hypervisor; the Makefile passes `-cpu max,-hypervisor` (lesson 7 §7) |
| POC 4: no `/dev/cxl/mem*` | CXL modules not in the initramfs, or `-M q35,cxl=on` missing |
| POC 2 prints nothing | wrong QEMU (needs `qemu-system-aarch64` from the lab build) or wrong machine options (`highmem=off` is required for the low ECAM) |
| POC 5 STM32 build: `nano.specs` not found | install `libnewlib-arm-none-eabi` |
| slow tests | no KVM; expected. POC 4 is the slowest (~40 s) |
