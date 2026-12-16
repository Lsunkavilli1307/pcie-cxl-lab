# Lesson 3: Enumeration: finding every device and giving it resources

**Read before:** lessons 1-2. **Hands-on:** `poc2-baremetal-host` (all of it, ~400 lines).

---

## 1. The job

At reset, the PCIe hierarchy is a dark tree. No bridge knows its bus number, no BAR has an
address, no bridge forwards anything. Before an OS (or a bare-metal driver) can use a
device, *someone* must:

1. **Discover** every function (scan buses, devices, functions).
2. **Number the buses** so config requests can be routed through bridges.
3. **Size and assign every BAR** inside the host bridge's address window.
4. **Program bridge windows** so memory requests are forwarded down the right branch.
5. **Enable** decoding/bus mastering.

On a PC, UEFI/BIOS does this before the OS (and Linux may redo parts). On embedded Arm,
U-Boot or Linux does it. In a GPU or a SmartNIC with an embedded host, *firmware* does it.
POC 2 does it from zero on AArch64 with no OS.

## 2. Discovery

Read the Vendor ID of `bus:dev.fn`. If nobody is there, the access ends in an
*Unsupported Request*, and the root complex returns **all ones** → Vendor ID `0xFFFF` means
"empty". (This is also how drivers detect a *surprise-removed* device: every read returns
`0xFFFFFFFF`. The POC 1 interrupt handler checks for exactly that.)

Only scan functions 1-7 if function 0's header type has bit 7 (multi-function) set.

## 3. Bridges and bus numbers

A bridge (root port, switch port) has a **type 1 header**. Its key fields:

```
0x18 Primary bus      the bus it sits on
0x19 Secondary bus    the bus directly below it
0x1A Subordinate bus  the highest bus number anywhere below it
0x20/0x22 Memory base/limit        non-prefetchable window (1 MiB granularity)
0x24/0x26 Prefetchable base/limit  + upper 32 bits at 0x28/0x2C
0x1C/0x1D I/O base/limit
```

**Routing rule:** a bridge forwards a *config* request downstream if the target bus is in
`[secondary, subordinate]`, and forwards a *memory* request if the address is inside one of
its windows. That is the whole routing logic of a PCIe switch.

### Depth-first numbering (what Linux, U-Boot and POC 2 do)
```
scan_bus(b):
  for each function f on bus b:
     size + assign BARs of f
     if f is a bridge:
        sec = ++last_bus
        f.primary = b; f.secondary = sec; f.subordinate = 0xFF   # open: forward everything below
        remember window start
        scan_bus(sec)                                            # recursion
        f.subordinate = last_bus                                 # close to what we found
        f.windows = [start, current allocation pointer]
```
Opening subordinate to 0xFF during the scan is essential: otherwise config requests for
deeper buses would not get through the bridge we are still exploring.

POC 2's result on the topology root port → switch → two downstream ports:
```
00:02.0 [1b36:000c] PCI bridge  (buses 02-05)
    02:00.0 [104c:8232] PCI bridge  (buses 03-05)        switch upstream port
        03:00.0 [104c:8233] PCI bridge  (buses 04-04)    downstream port 1
            04:00.0 [1234:11e8] edu, BAR0 10300000-103fffff
        03:01.0 [104c:8233] PCI bridge  (buses 05-05)    downstream port 2 (empty slot)
```
Note: an empty hot-plug slot still gets a bus number (05), so a device plugged in later has
somewhere to go. Linux reserves extra bus numbers and window space for hot-plug ports for
the same reason (`pci=hpbussize=`, `hpmmiosize=`).

## 4. Resource assignment

The host bridge owns an address window (QEMU virt: 0x10000000-0x3EFEFFFF for 32-bit
MMIO). Every BAR must get a naturally aligned piece of it, and every bridge window must
cover all the BARs below it. POC 2 uses two "bump allocators" (non-prefetchable and
prefetchable) and aligns to 1 MiB at every bridge boundary.

Its built-in check `every BAR lies inside the windows of all bridges above it` is the
invariant that makes routing work; if it is violated, MMIO to that device silently goes
nowhere (reads return all ones). The test that reads the edu ID through two levels of
switch ports proves the windows are right.

Real firmware is smarter (sort BARs by size to reduce waste, keep 64-bit prefetchable
BARs above 4 GiB, reserve space for hot-plug, honour `_DSM`/ACPI hints), but the core
idea is this.

## 5. After enumeration: drivers

Enumeration only gives addresses. A driver then:
- matches vendor/device IDs (Linux: `pci_device_id` table),
- enables memory decoding and bus mastering,
- maps BARs, sets the DMA mask, sets up interrupts.

In POC 2, `test_vaccel()` plays the driver; in POC 1, `vaccel_probe()` does it inside Linux.
Compare the two side by side: same steps, different environment.

## 6. Bare-metal specifics you can talk about in interviews

- **No MMU = Device memory.** POC 2 runs with the MMU off, so all data accesses are
  Device-nGnRnE (uncached, strongly ordered). DMA is automatically coherent, but
  **unaligned accesses fault**, so the code is built with `-mstrict-align` and uses byte
  loops for `memcpy`/`memset`. Real firmware turns on the MMU and caches and then must do
  cache maintenance (clean before the device reads a buffer, invalidate before the CPU
  reads what the device wrote) unless the interconnect is I/O-coherent.
- **Barriers before the doorbell.** `dsb()` makes sure the descriptor is in memory before
  the MMIO write that tells the device to fetch it.
- **Lost wake-up race.** `wait_for_irq()` masks IRQs while checking the condition and
  executes `WFI` masked: WFI still wakes for a pending interrupt, so an interrupt arriving
  between the check and the WFI is not lost.

## 7. Check yourself

1. Why open subordinate to 0xFF before recursing?
2. A device's BAR is outside its parent bridge's memory window. What does the CPU read?
3. Why does an empty downstream port still consume a bus number?
4. What decides whether a BAR goes into the prefetchable window?
5. How does a driver notice a surprise-removed device?

## 8. Read next
- U-Boot `drivers/pci/pci-uclass.c` (`pci_auto_config_devices`) and Linux
  `drivers/pci/probe.c` (`pci_scan_bridge_extend`): compare with `poc2-baremetal-host/src/pci.c`.
- MindShare chapter 3 (address spaces and transaction routing).
