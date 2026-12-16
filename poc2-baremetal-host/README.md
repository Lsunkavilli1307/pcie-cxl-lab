# POC 2: Bare-metal PCIe host stack (AArch64, QEMU `virt`)

**Lessons:** 2, 3, 4. **Time:** 1-2 weeks.

What firmware does before any OS exists: enumerate a PCIe hierarchy through ECAM, number
buses, size and place every BAR, open bridge windows, walk capabilities, and then drive a
device (the POC 1 accelerator) with polled DMA and **MSI-X interrupts routed through the
Arm GIC**, with no Linux, no libc, ~900 lines total.

## Topology under test
```
00:00.0 host bridge
00:01.0 root port rp1 ── 01:00.0 vaccel                      (POC 1 device)
00:02.0 root port rp2 ── 02:00.0 switch upstream port
                            ├── 03:00.0 downstream port ── 04:00.0 edu
                            └── 03:01.0 downstream port (empty hot-plug slot)
```

## Run
```sh
make test     # needs the lab QEMU (aarch64 build includes vaccel)
make run      # interactive; Ctrl-A X quits
```
Expected (abridged):
```
[PASS] enumeration found 8 functions on 6 buses
00:02.0 [1b36:000c] PCI bridge  (buses 02-05)
    02:00.0 [104c:8232] PCI bridge  (buses 03-05)
        03:00.0 [104c:8233] PCI bridge  (buses 04-04)
            04:00.0 [1234:11e8] Unclassified
                BAR0 10300000-103fffff 32-bit (1024 KiB)
[PASS] every BAR lies inside the windows of all bridges above it
[PASS] edu behind the switch answers MMIO at 0x10300000 (id 0x010000ed)
  MSI-X table at BAR4+0x0 -> 10101000; vector 0 => write 0x50 to 0x8020040 (GIC INTID 80)
[PASS] 50 jobs completed by MSI-X interrupt (50 IRQs, avg 81 us/job)
POC2 ALL TESTS PASSED
```
QEMU exits with the test result through **semihosting** (`SYS_EXIT_EXTENDED`), so CI can use it.

## Files
| File | What to learn from it |
|---|---|
| `src/start.S` | EL1 entry, stack, BSS, **vector table**, register save/restore, semihosting exit |
| `src/link.ld` | load address, stack, a 4 MiB identity-mapped DMA region |
| `src/lib.c` | PL011 UART, `printf`, byte-wise `memcpy` (MMU off ⇒ no unaligned accesses), generic timer |
| `src/pci.c` | **the host stack**: ECAM accessors, BAR sizing, depth-first enumeration, bridge windows, capability walk |
| `src/gic.c` | GICv2 distributor/CPU interface, GICv2m MSI frame, IRQ dispatch |
| `src/main.c` | topology checks, vaccel bare-metal driver: ring, doorbell, fence polling, MSI-X programming, WFI-based waiting |

## Things to be able to explain
- Why config writes to the bridge happen *before* recursing (subordinate = 0xFF).
- Why window starts are 1 MiB aligned, and why prefetchable BARs get a separate window.
- Why `dsb` before the doorbell; why `wait_for_irq()` masks IRQs around `WFI`.
- What changes when the MMU and caches are on (cache maintenance for DMA buffers, memory
  attributes Device-nGnRE for MMIO vs Normal for RAM).

## Extensions
1. Turn on the MMU with an identity map (Device memory for MMIO/ECAM, Normal cacheable for
   RAM) and add `dc cvac`/`dc ivac` maintenance around DMA buffers.
2. Use the high ECAM and 64-bit MMIO window (`-M virt,highmem=on`) and place BAR2 above 4 GiB.
3. GICv3 + ITS instead of GICv2m (`-M virt,gic-version=3`): ITS command queue, device table.
4. Port the stack to U-Boot style driver model or to Zephyr (`pcie` subsystem) on `qemu_cortex_a53`.
5. Add PCIe link status reading (Link Status register of the root port) and hot-plug detection on the empty downstream port.
