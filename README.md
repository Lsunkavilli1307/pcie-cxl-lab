# pcie-cxl-lab

Hands-on PCIe and CXL engineering on emulated hardware (QEMU) plus a real microcontroller:
a device model and its Linux driver, a bare-metal host stack, error recovery and hot-plug,
a CXL memory topology, and retimer management firmware for a Cortex-M0.

Every POC builds and runs from one command, and prints PASS/FAIL checks.

| POC | What | Key skills | Test |
|---|---|---|---|
| [0](poc0-edu-driver) | Warm-up: PCI driver for QEMU's `edu` device | probe, BARs, MSI, DMA mask, coherent DMA | 14 checks |
| [1](poc1-vaccel) | **vaccel**: virtual PCIe accelerator, QEMU device model + Linux driver | device modelling, command ring, doorbell, fence, MSI-X/INTx, BAR mmap, input validation | 18 checks × 2 IRQ modes + bench |
| [2](poc2-baremetal-host) | Bare-metal AArch64 PCIe host stack | ECAM, enumeration, BAR sizing, bridge windows, capabilities, GICv2m MSI-X, vector table | 16 checks |
| [3](poc3-aer-hotplug) | Error recovery, resets, hot-plug | AER (corr./non-fatal/fatal), hang recovery, FLR, pciehp, QMP automation, object lifetime | 21 checks |
| [4](poc4-cxl) | CXL 2.0 Type-3 memory | CEDT/CFMWS, HDM decoders, interleaved regions, mailbox, poison, NUMA tiering, device-DAX | 14 checks |
| [5](poc5-retimer-fw) | Retimer management firmware (STM32F091 + BeagleBone) | LTSSM/EQ sequencing, fallback, telemetry, I2C target, A/B update + rollback, bootloader, watchdog | 28 checks |

## Quick start (Ubuntu 24.04, x86_64)
```sh
make setup        # apt packages + build QEMU 9.2 with the vaccel device (once, ~30 min)
make test-all     # all POCs, ~2-4 min without KVM
make poc1         # one POC
```
Details and troubleshooting: [docs/setup.md](docs/setup.md).

## How to study this repo
Start with [docs/00-study-guide.md](docs/00-study-guide.md). It gives the order (lesson →
code tour → run → exercises), about 12 weeks at a steady pace. The lessons are in
[docs/lessons](docs/lessons).

## How it is put together
```
tools/            QEMU build (+ vaccel integration), initramfs builder, guest runner, QMP client
docs/lessons/     8 lessons: PCIe layers → config space → enumeration → interrupts → DMA →
                  RAS → CXL → retimers/management firmware
poc0..poc5/       each with README (what/why/run/code tour/extensions), Makefile, tests
ext/              (generated) QEMU source/build
out/              (generated) build outputs and test logs
```
Guests boot the stock Ubuntu kernel with a tiny busybox initramfs; drivers are built
against the matching headers, so no kernel compile is needed. Tests run the guest, execute
a script inside it, power off, and grep the log: CI-friendly.

## Scope, stated honestly
- PCIe/CXL hardware is **emulated** by QEMU: the software interfaces (config space, BARs,
  MMIO, DMA, MSI-X, AER, hot-plug, CXL decoders and mailbox) are faithful; link-layer and
  electrical behaviour are not emulated. Performance numbers measure the emulator.
- POC 5's SerDes/channel is a **behavioural model**; the management firmware around it is
  real C for a Cortex-M0 (builds for the Nucleo-F091RC) and is tested in a simulator that
  runs the same code.
