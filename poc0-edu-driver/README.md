# POC 0: Warm-up: a complete PCI driver for QEMU's `edu` device

**Lessons:** 1, 2, 4 (MSI), 5 (DMA basics). **Time:** 1-2 days to understand fully.

QEMU ships a small teaching device, `edu` (vendor `1234`, device `11e8`), with MMIO
registers, a factorial unit, MSI/INTx interrupts and a tiny DMA engine. Before building
our own device (POC 1) we write a correct driver for a device that is known to work, so
any later bug is in *our* device, not in our understanding.

## What it does
- `driver/edu_drv.c` (≈250 lines): probe → enable → map BAR0 → 28-bit DMA mask →
  bus master → MSI (INTx fallback) → `/dev/edu` with three ioctls.
- `user/edu_test.c`: checks ID, liveness, factorial (interrupt-driven) and DMA round trips.
- `guest-test.sh`: runs inside the guest; dumps the PCI list and raw config space first.

## Run
```sh
make test        # builds driver + test, boots QEMU (stock distro QEMU is fine), runs, powers off
make shell       # same guest, interactive; try: insmod /lab/edu_drv.ko; /lab/edu_test
```
Expected:
```
edu 0000:00:03.0: edu id 0x010000ed (v1.0), BAR0 at [mem 0xfea00000-0xfeafffff]
edu 0000:00:03.0: using MSI, irq 24
[PASS] factorial(12) = 479001600 (expect 479001600)
[PASS] DMA round trip 4096 bytes, 0 mismatches
EDU TEST PASSED: 0 failure(s)
```

## Code tour (read in this order)
1. `edu_probe()`: the six numbered steps are the skeleton of every PCI driver.
2. `edu_irq()`: why it reads IRQ status first and returns `IRQ_NONE` (shared INTx).
3. `edu_dma_roundtrip()`: `dma_alloc_coherent` gives a CPU pointer *and* a bus address;
   the device only ever sees the bus address.
4. `guest-test.sh`: the raw config-space hexdump; decode it with lesson 2, section 2.

## Exercises
1. Force INTx: change the `pci_alloc_irq_vectors` flags; what changes in `/proc/interrupts`?
2. Remove `dma_set_mask_and_coherent`: what does the DMA test do and why? (Hint: edu masks addresses to 28 bits.)
3. Add a `read()` to `/dev/edu` that returns the device buffer via DMA.

## Interview questions this answers
- Walk me through a PCI driver's probe function.
- What is a DMA mask and when does it matter?
- How does a driver handle a shared interrupt line?
