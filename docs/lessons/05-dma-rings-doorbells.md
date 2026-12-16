# Lesson 5: DMA, command rings, doorbells and fences

**Read before:** lessons 1, 2, 4. **Hands-on:** POC 1: `vaccel.c` (device side),
`vaccel_drv.c` (`vaccel_submit`), `vaccel_hw.h` (the contract between them).

This is the heart of every high-performance device: GPU, NVMe SSD, NIC, AI accelerator.
Learn this lesson well; interviewers at NVIDIA-type companies go deep here.

---

## 1. Why DMA

Moving 4 MiB with the CPU doing `readl`/`writel` would take millions of slow MMIO
transactions. With **DMA (Direct Memory Access)** the device itself issues memory
read/write TLPs to host RAM (it becomes a *bus master*). The CPU only describes the work.

Requirements in the driver:
- `pci_set_master()`: COMMAND bit 2. Without it the device's requests are blocked
  (POC 1's device model checks this before every DMA, as real hardware does).
- `dma_set_mask_and_coherent(dev, DMA_BIT_MASK(n))`: which addresses the device can drive.
  edu: 28 bits (POC 0), vaccel: 64 bits.
- DMA addresses ≠ CPU virtual addresses. Get them from the DMA API
  (`dma_alloc_coherent`, `dma_map_single`, `dma_map_sg`). With an **IOMMU** the DMA address
  is translated per device; that both protects memory and lets a 32-bit device reach high RAM.

## 2. The command ring (descriptor ring)

```
host RAM (driver allocates, dma_alloc_coherent)
 ring_base
   +---------+---------+---------+---------+-----+---------+
   | desc 0  | desc 1  | desc 2  | desc 3  | ... | desc 255|   64 bytes each
   +---------+---------+---------+---------+-----+---------+
        ^ HEAD (device consumes)        ^ TAIL (driver produces)
```
- The **driver** writes descriptors at TAIL, then writes the new TAIL into the device's
  `RING_TAIL` register: that MMIO write is the **doorbell**.
- The **device** fetches descriptors from HEAD to TAIL by DMA, executes them, and advances HEAD.
- Empty when HEAD == TAIL. The driver never fills the last slot (otherwise "full" would
  look like "empty").

vaccel descriptor (from `vaccel_hw.h`, the shared contract):
```c
struct vaccel_desc {          /* 64 bytes, little-endian */
	u32 opcode;   /* NOP, COPY, FILL, CRC32, SCALE */
	u32 flags;    /* SRC_DEV / DST_DEV: offset in BAR2 instead of host DMA address; IRQ */
	u64 src, dst;
	u32 len, arg;
	u64 cookie;
	u32 status;   /* written back by the device */
	u32 result;   /* e.g. CRC32 */
	u32 rsvd[4];
};
```
NVMe (submission/completion queues), GPU push buffers / channels, NIC TX/RX rings: all are
variations of this.

## 3. Completion: how the driver learns a job finished

Options, from worst to best:
1. **Poll a register** (`readl(RING_HEAD)`): slow MMIO read, CPU busy.
2. **Write-back into the descriptor**: device DMA-writes `status` into the descriptor.
3. **Fence / semaphore write-back**: device DMA-writes a monotonically increasing counter to
   a host address after finishing work. The driver compares it with the sequence number it
   is waiting for. This is how GPUs signal completion ("fences", "semaphores", "timeline
   values").

vaccel does 2 and 3, then raises MSI-X. The driver waits like this:
```c
target = vd->submitted + count;
...
wait_event_timeout(vd->wq, (s32)(READ_ONCE(*vd->fence) - target) >= 0 || ..., tmo);
```
The `(s32)(a - b) >= 0` comparison handles counter wrap-around (the same trick as
`time_after()` in the kernel).

## 4. Memory ordering: the subtle part

Two orderings must hold:

1. **Descriptor before doorbell.** The device may fetch the descriptor the instant it sees
   the doorbell. All descriptor stores must be visible in memory *before* the MMIO write:
   ```c
   dma_wmb();                          /* descriptors visible to the device */
   writel(tail, regs + RING_TAIL);     /* doorbell */
   ```
   (`writel` already orders prior normal-memory writes on most architectures; the explicit
   barrier documents intent and is what reviewers look for.) POC 2 uses `dsb()` for the
   same reason.

2. **Fence before payload reads.** After seeing the fence, read the descriptor status only
   after a read barrier (`dma_rmb()`), so the CPU does not use stale values it read before
   the fence changed.

On the device side ordering is guaranteed by PCIe itself: posted writes from one device are
delivered in order, so "data, then status write-back, then fence, then MSI-X" arrives in
that order.

## 5. Coherent vs streaming DMA, and caches

- `dma_alloc_coherent`: memory the CPU and device can both access at any time without cache
  maintenance (rings, fences). POC 1 uses it for the ring, the fence and the per-file
  4 MiB host buffer.
- `dma_map_single/sg` (streaming): for existing buffers (e.g. user pages). Ownership passes
  between CPU and device; on non-coherent systems the API does cache clean/invalidate at
  map/unmap/sync.
- x86 and most server Arm systems are I/O-coherent; many embedded SoCs are not. That is
  exactly where firmware/driver bugs hide.

## 6. Security: never trust user-supplied addresses

User space submits jobs with **offsets into buffers it owns**, never raw bus addresses. The
driver validates bounds and translates:
```c
if (off > limit || len > limit - off) return -EINVAL;   /* overflow-safe check */
*out = dev ? off : vf->hostbuf_dma + off;
```
Otherwise a user could make the device DMA over kernel memory. GPU drivers do the same
validation on command buffers (or rely on per-process GPU page tables / IOMMU contexts).
The selftest checks this:
```
[PASS] out-of-bounds host offset rejected by driver (-EINVAL)
[PASS] out-of-bounds device offset rejected by driver (-EINVAL)
```

## 7. Device memory (BAR2) and zero-copy

vaccel has 16 MiB of device memory exposed through a prefetchable BAR. User space can
`mmap` it (write-combining) and read/write it directly, and the device can DMA between host
RAM and its own memory ("H2D", "D2H", "D2D" copies). That mirrors GPU VRAM:
`cudaMemcpy(HostToDevice)` is a DMA job like `VACCEL_OP_COPY` with `DST_DEV`.

## 8. The device side (QEMU model) in one paragraph

`vaccel_mmio_write(RING_TAIL)` → `vaccel_kick()` arms a timer (to model latency, so
completion is asynchronous like real hardware) → `vaccel_process()` loops HEAD→TAIL:
`pci_dma_read` the descriptor, execute (bounce buffer of 4 KiB, `pci_dma_read/write`),
`pci_dma_write` status/result back, advance HEAD, then write the fence and raise MSI-X
(`msix_notify`) or INTx (`pci_set_irq`). `pci_dma_*` respects bus mastering and would go
through a virtual IOMMU if one is configured, which makes the model faithful to what a
real device sees.

## 9. Check yourself
1. Why is a doorbell a write and never a read?
2. What goes wrong without `dma_wmb()` before the doorbell?
3. Why does the ring keep one slot empty?
4. Why is a fence counter better than reading a HEAD register?
5. Why must the driver translate offsets instead of accepting DMA addresses?
6. When is `dma_alloc_coherent` the wrong choice?

## 10. Read next
- Linux `Documentation/core-api/dma-api-howto.rst` (https://docs.kernel.org/core-api/dma-api-howto.html)
- Linux `Documentation/memory-barriers.txt`, section "DEVICE I/O BARRIERS"
- NVMe base spec, "Submission Queue / Completion Queue" (same pattern, real product)
