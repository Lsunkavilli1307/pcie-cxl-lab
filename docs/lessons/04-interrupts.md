# Lesson 4: Interrupts: INTx, MSI, MSI-X

**Read before:** lessons 1-2. **Hands-on:** POC 1 driver `vaccel_setup_irqs()` (Linux),
POC 2 `setup_msix()` + `gic.c` (bare metal), POC 0 (MSI).

---

## 1. Three generations of the same idea

| | INTx | MSI | MSI-X |
|---|---|---|---|
| What it is | 4 virtual "wires" (INTA-D) emulated with Assert/Deassert **messages** | device writes a value to an address | same, but each vector has its own address/data |
| Triggering | **level**: active until cleared | edge | edge |
| Vectors | 1 (shared) | up to 32, contiguous | up to **2048**, independent |
| Per-vector masking | no | optional | yes |
| Where configured | interrupt pin/line in config space | MSI capability (config space) | **table in a BAR** |
| Sharing | many devices share a line | no | no |

### INTx (legacy)
PCIe has no interrupt wires, so it sends `Assert_INTA` / `Deassert_INTA` messages that the
root complex turns back into a level on an interrupt controller input (IO-APIC on x86).
Because many devices share a line, every handler must check "was it me?":
```c
st = readl(IRQ_STATUS);
if (!st || st == ~0u) return IRQ_NONE;   /* not ours, or device gone */
```
That costs an MMIO **read** (slow, lesson 1) on every interrupt. The line stays asserted
until the driver clears the cause (W1C register), otherwise the interrupt fires forever.
POC 1 tests this path with `insmod vaccel_drv.ko force_intx=1`
(`/proc/interrupts` shows `IO-APIC 23-fasteoi vaccel`).

### MSI / MSI-X
The device performs a **memory write** (MWr TLP) of `data` to `address`. The interrupt
controller is listening at that address:
- x86: addresses `0xFEExxxxx` go to the local APIC of a CPU; the data selects the vector.
- Arm GICv2m (POC 2): writing the SPI number to `MSI_SETSPI_NS` raises that SPI.
- Arm GICv3 ITS: writes go to `GITS_TRANSLATER`; the ITS translates (DeviceID, EventID).

Benefits: no sharing (no "was it me?" read), several vectors per device (one per queue,
per CPU), and the interrupt is **ordered with DMA writes**. Because posted writes from a
device arrive in order, if the device writes data and *then* the MSI, the data is in memory
when the handler runs. That is why the POC 1 driver can trust the fence value it reads in
the handler path.

## 2. MSI-X in detail

The MSI-X capability (ID 0x11) points into a BAR:
```
Message Control: bit15 MSI-X Enable, bit14 Function Mask, bits10:0 table size - 1
Table Offset/BIR: which BAR + offset of the table
PBA Offset/BIR:   pending bit array
```
Each table entry is 16 bytes:
```
+0  Message Address low
+4  Message Address high
+8  Message Data
+12 Vector Control (bit0 = masked)
```
POC 2 programs it by hand:
```
MSI-X table at BAR4+0x0 -> 10101000; vector 0 => write 0x50 to 0x8020040 (GIC INTID 80)
```
Order used: set Enable + Function Mask, fill the entry, unmask the entry, clear Function
Mask. If a vector is masked when the event happens, the device sets its **pending bit**
and sends the message when unmasked.

In Linux you never touch the table: `pci_alloc_irq_vectors(pdev, 2, 2, PCI_IRQ_MSIX)` +
`request_irq(pci_irq_vector(pdev, i), ...)`. POC 1 uses vector 0 for "jobs done" and vector
1 for "device error", which is the common pattern (NVMe: one vector per queue; GPUs: separate
vectors for engines, faults, display).

## 3. Interrupt moderation: one interrupt per batch

An interrupt per tiny job would drown the CPU. POC 1 sets the `IRQ` flag only on the **last
descriptor of a batch**: 64 jobs, one doorbell, one interrupt. The selftest checks it:
```
[PASS] batch of 64 FILL jobs with one doorbell
[PASS] batch raised exactly 1 completion interrupt(s)
```
NICs/GPUs go further: interrupt coalescing timers, NAPI-style polling under load.

## 4. Linux interrupt flow (what to say when asked)

device MWr → IOMMU interrupt remapping (if enabled) → APIC/GIC → CPU vector → generic IRQ
layer → your **hard IRQ handler** (top half: acknowledge, record, wake; keep it short) →
optional threaded handler / workqueue (bottom half). POC 1's handlers only W1C the cause,
bump a counter and `wake_up()` the waiting submitter.

## 5. Bare-metal interrupt flow (POC 2)

1. Vector table: `VBAR_EL1` points at `vectors` in `start.S`; IRQ from EL1 → offset 0x280.
2. Assembly saves registers, calls `exception_handler()`.
3. `GICC_IAR` read = acknowledge + get INTID; dispatch; `GICC_EOIR` write = done.
4. GIC distributor setup: enable, priority, target CPU, **edge** configuration (MSIs are
   edge), set-enable bit.

## 6. Check yourself
1. Why must an INTx handler read a status register, and why is that bad for performance?
2. Why are MSIs ordered with respect to the device's earlier DMA writes?
3. What is the Function Mask bit for?
4. Where does the MSI-X table live, and why not in config space?
5. What happens to an MSI-X message raised while its vector is masked?

## 7. Read next
- Linux `Documentation/PCI/msi-howto.rst` (https://docs.kernel.org/PCI/msi-howto.html)
- Arm GICv2m: QEMU `hw/intc/arm_gicv2m.c` (short, readable).
