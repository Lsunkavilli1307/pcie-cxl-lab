# Lesson 2: Configuration space and BARs

**Read before:** lesson 1. **Hands-on:** `poc1-vaccel/user/pcicfg.c` (an `lspci -vvv` from
scratch) and `poc2-baremetal-host/src/pci.c` (`size_and_assign_bars`).

---

## 1. What config space is

Every PCI function has a small private memory called **configuration space**. It is how
software finds out *what* a device is and tells it *where* to live, before any driver runs.

- PCI: 256 bytes per function.
- PCIe: **4096 bytes** per function. The first 256 bytes are PCI-compatible; 0x100-0xFFF
  hold **extended capabilities** (AER, SR-IOV, DVSEC for CXL, ...).

Think of it as the label + control panel glued to every device: a fixed-format sticker
(IDs, class) plus a few switches (enable memory decoding, enable DMA) and some slots the
firmware fills in (addresses).

## 2. The type 0 header (endpoints), byte by byte

```
offset  31            16 15             0
0x00   | Device ID      | Vendor ID      |   who made it, which product
0x04   | Status         | Command        |   Command: bit1 MEM decode, bit2 BUS MASTER, bit10 INTx disable
0x08   | Class code (24 bits)  | Rev ID  |   0x120000 = processing accelerator
0x0C   | BIST | HdrType | LatTmr | Cache |   HdrType bit7 = multi-function; low bits 0 = endpoint, 1 = bridge
0x10   | BAR0                            |
0x14   | BAR1                            |
0x18   | BAR2                            |   up to 6 BARs (64-bit BARs use two slots)
0x1C   | BAR3                            |
0x20   | BAR4                            |
0x24   | BAR5                            |
0x28   | CardBus CIS                     |
0x2C   | Subsystem ID   | Subsys Vendor  |
0x30   | Expansion ROM base              |
0x34   | reserved              | CapPtr  |   start of the capability list
0x38   | reserved                        |
0x3C   | MaxLat | MinGnt | IntPin | IntLine |  IntPin 1 = INTA#
```

Real output from POC 0 (QEMU edu device):
```
00000000  34 12 e8 11 03 01 10 00  10 00 ff 00 00 00 00 00
          ^^^^^ ^^^^^ ^^^^^ ^^^^^  ^^ ^^^^^^^^
          vendor dev  cmd   status rev class 00ff00
00000010  00 00 a0 fe ...           BAR0 = 0xfea00000 (32-bit memory)
00000030  00 00 00 00 40 00 00 00  ... 0b 01        CapPtr 0x40; IRQ line 11, pin A
```
Read it: vendor `0x1234`, device `0x11e8`, COMMAND `0x0103` (I/O + memory decode + SERR),
STATUS bit 4 set = "I have a capability list", class `00ff00`.

## 3. BARs: how a device gets an address

A device has registers and memory, but at power-on it has **no address**. Firmware/OS must
pick a free window in the physical address map and tell the device: "answer to addresses
0xFE800000-0xFE800FFF". That is what a **Base Address Register** holds.

### BAR format (memory BAR)
```
bit 0      0 = memory, 1 = I/O
bits 2:1   00 = 32-bit, 10 = 64-bit (uses the next BAR for the upper 32 bits)
bit 3      prefetchable (reads have no side effects: may be cached/combined)
bits 31:4  base address (low bits are hard-wired to 0 by the device)
```

### Sizing: the all-ones trick
The device does not *tell* you its BAR size directly. You find it like this:

1. Turn off memory decoding in COMMAND (otherwise the device briefly answers at a bogus address).
2. Save the BAR, write `0xFFFFFFFF`.
3. Read it back. The device only lets you set the bits that can vary; the low bits it
   needs for its size stay 0. For a 4 KiB BAR you read `0xFFFFF000` (plus the type bits).
4. `size = ~(value & ~0xF) + 1` → `~0xFFFFF000 + 1 = 0x1000`.
5. Restore, assign a naturally aligned address (a 16 MiB BAR must start on a 16 MiB
   boundary), write it, re-enable decoding.

POC 2 does exactly this (`pci.c: size_and_assign_bars`) and its output proves it:
```
01:00.0 [1234:acc1] Processing accelerator
    BAR0 10100000-10100fff 32-bit (4 KiB)            registers
    BAR2 20000000-20ffffff 64-bit pref (16384 KiB)   device memory, 64-bit + prefetchable
    BAR4 10101000-10101fff 32-bit (4 KiB)            MSI-X table
```

### Prefetchable vs not
- **Registers** (BAR0): reading STATUS may clear a bit; the CPU must never read it
  speculatively or merge writes. → *non-prefetchable*, mapped uncached (`ioremap`).
- **Device memory** (BAR2, like GPU VRAM): plain memory, no side effects. → *prefetchable*,
  can be mapped **write-combining** so the CPU can batch writes into bursts. The POC 1
  driver does this in `vaccel_mmap()` (`pgprot_writecombine`). GPU drivers do the same for
  VRAM apertures. This is why "resizable BAR" matters for gaming GPUs: a bigger
  prefetchable window to VRAM.

### Why 64-bit BARs
A 32-bit BAR must live below 4 GiB. Modern GPUs expose 16-80 GiB of memory; that only fits
above 4 GiB, so the BAR must be 64-bit.

## 4. Capability lists

Features are described by **capabilities**: a linked list inside config space.

- **Standard list** (0x40-0xFF): starts at the pointer in 0x34. Each entry: `[ID][next]...`
  - 0x01 Power Management, 0x05 MSI, **0x10 PCI Express**, **0x11 MSI-X**
- **Extended list** (0x100-0xFFF, PCIe only): header `[ID:16][version:4][next:12]`
  - 0x0001 **AER**, 0x0010 SR-IOV, **0x0023 DVSEC** (CXL uses this to identify itself)

POC 1's `pcicfg` walks both lists; output for vaccel:
```
cap @0x80: 0x10 PCI Express v2, type Endpoint; link cap Gen1 x1; FLR capable
cap @0x40: 0x11 MSI-X 2 vectors, disabled; table BAR4+0x0, PBA BAR4+0x800
ecap @0x100: 0x0001 Advanced Error Reporting v2; uncorrectable ... severity 0x00462030
```
Notice the list order is not address order: the PCIe capability at 0x80 points to MSI-X
at 0x40. Software must follow the pointers.

The **PCI Express capability** holds the device type (endpoint, root port, switch port),
the link capabilities (max speed/width) and the link *status* (what was actually trained).
It is where Linux reads `current_link_speed` in sysfs. (QEMU reports Gen1 x1 by default
for emulated links; real hardware shows e.g. "Gen5 x16".)

## 5. How the CPU reaches config space

- **Legacy x86:** I/O ports `0xCF8` (address) / `0xCFC` (data). 256 bytes only.
- **ECAM** (Enhanced Configuration Access Mechanism): config space of every function is
  plain memory in a big window:
  ```
  address = ECAM_BASE + (bus << 20) + (device << 15) + (function << 12) + offset
  ```
  256 buses × 32 devices × 8 functions × 4 KiB = 256 MiB. Firmware tells the OS where it
  is (ACPI `MCFG` table on x86/Arm servers, device tree on embedded Arm).
  POC 2 uses ECAM at `0x3F000000` on QEMU `virt`: every config access in it is just a
  `volatile` pointer dereference into that window.

## 6. Linux view

- `/sys/bus/pci/devices/0000:01:00.0/config` - raw config space (what `pcicfg` reads)
- `.../resource` - BAR start/end/flags assigned by the kernel
- `.../resource2_wc` - a write-combining mmap of BAR2 (because it is prefetchable)
- `pci_enable_device()` sets MEM decode; `pci_set_master()` sets BUS MASTER;
  `pcim_iomap_regions()` claims and maps BARs. All three are in `vaccel_probe()`.

## 7. Check yourself

1. You write all-ones to a BAR and read back `0xFFC0000C`. Type? Prefetchable? Size?
2. Why must memory decoding be disabled while sizing?
3. Why must a 1 MiB BAR be aligned to 1 MiB?
4. Why is BAR2 of vaccel mapped write-combining but BAR0 is not?
5. Compute the ECAM address for bus 2, device 0, function 0, offset 0x100 with base 0x3F000000.

(1: 64-bit (bits 2:1 = 10), prefetchable (bit 3), size 4 MiB. 5: 0x3F000000 + 0x200000 + 0x100 = 0x3F200100.)

## 8. Read next
- MindShare *PCI Express Technology 3.0*, chapter 4 (configuration overview).
- OSDev wiki "PCI" and "PCI Express" pages (good, compact register tables).
