# POC 1: vaccel, a virtual PCIe accelerator: QEMU device model + Linux driver

**Lessons:** 2, 4, 5. **Time:** 2-3 weeks to understand and extend. **The main project.**

A small "GPU-like" PCIe accelerator built from both sides, the way a pre-silicon team works:
1. the **device model** in QEMU (what the hardware does),
2. the **Linux driver** (what the OS does),
3. the **programming-model header** shared by both (`include/vaccel_hw.h`), the single
   source of truth, like a register spec generated from RTL.

```
 user space          vaccel_tool  (selftest, bench, inject)
                         | ioctl / mmap
 kernel              vaccel_drv.ko: ring, fence, MSI-X, validation, recovery
                         | MMIO (BAR0)         ^ DMA + MSI-X
 PCIe (emulated)  -------+---------------------+---------------
 device (QEMU)       vaccel.c: registers, DMA engine, devmem (BAR2), AER, FLR
```

## The device (`qemu/vaccel.c`, `docs/vaccel-spec.md`)
| | |
|---|---|
| IDs | `1234:acc1`, class `1200` (processing accelerator) |
| BAR0 | 4 KiB registers: ID, CTRL, STATUS, IRQ status/mask, ring base/size/head/tail, fence, counters, telemetry, fault injection |
| BAR2 | 16 MiB device memory ("VRAM"), 64-bit prefetchable, CPU-mappable |
| BAR4 | MSI-X table + PBA, 2 vectors (done, error) |
| Caps | PCIe endpoint, MSI-X, AER (0x100), FLR |
| Engine | 64-byte descriptors in a host ring: NOP, COPY, FILL, CRC32, SCALE (u32 multiply); src/dst in host RAM or device memory; status/result write-back; fence write-back; asynchronous completion via a timer |

## The driver (`driver/vaccel_drv.c`)
- probe: enable, map BAR0/BAR2, 64-bit DMA, bus master, ring + fence (`dma_alloc_coherent`),
  MSI-X with INTx fallback (`force_intx=1`), `pci_save_state`, `/dev/vaccelN`.
- submit (`VACCEL_IOC_SUBMIT`): up to 64 jobs per call, validated and translated
  (user gives offsets, never bus addresses), one doorbell, IRQ only on the last descriptor,
  sleep on the fence, read back per-job status.
- mmap: offset 0 = per-file 4 MiB DMA buffer; offset 0x10000000 = BAR2 (write-combining).
- RAS (used by POC 3): timeout → engine reset; AER `error_detected/mmio_enabled/slot_reset/resume`;
  FLR `reset_prepare/reset_done`; hot-unplug with open files (kref).
- sysfs: `recoveries`, `aer_events`, `irqs_done`, `irqs_error`, `irq_mode_msix`.

## Run
```sh
../tools/build-qemu.sh     # once: QEMU 9.2 with vaccel compiled in (~20-30 min)
make test                  # driver + tools, boot, MSI-X selftest + bench, INTx selftest
make shell                 # explore: /lab/pcicfg 0000:01:00.0 ; /lab/vaccel_tool info
```
Expected (abridged):
```
cap @0x40: 0x11 MSI-X 2 vectors, enabled; table BAR4+0x0, PBA BAR4+0x800
[PASS] COPY host->device 1 MiB, verified through BAR2 mmap
[PASS] CRC32 of host data: device 0xd424bdc1 cpu 0xd424bdc1
[PASS] batch raised exactly 1 completion interrupt(s)
[PASS] 640 more descriptors: ring wraps around correctly
[PASS] out-of-bounds host offset rejected by driver (-EINVAL)
NOP round trip (doorbell -> IRQ -> wake): avg 112.4 us ...
POC1 ALL TESTS PASSED
```
(Bandwidth/latency numbers measure QEMU's emulation on the host CPU, not PCIe. Say so if asked.)

## Code tour
1. `include/vaccel_hw.h`: read the whole contract first.
2. `qemu/vaccel.c`: `vaccel_realize` (BARs, capabilities) → `vaccel_mmio_write`
   (doorbell → `vaccel_kick`) → `vaccel_process` (the engine) → `vaccel_execute`.
3. `driver/vaccel_drv.c`: `vaccel_probe` → `vaccel_hw_init` → `vaccel_submit` → IRQ handlers.
4. `user/vaccel_tool.c` `cmd_selftest`: each check maps to one feature.
5. `user/pcicfg.c`: config space decoding (lesson 2).

## Extensions (pick 1-2 and make them yours)
1. **Multiple rings / engines** with one MSI-X vector each (like GPU copy vs compute engines).
2. **Scatter-gather**: user buffers pinned with `pin_user_pages` + `dma_map_sg`, descriptor chains.
3. **Completion ring** instead of a fence (NVMe-style CQ with phase bit).
4. **IOMMU**: boot with `-device intel-iommu` + `intel_iommu=on`; watch DMA addresses change; add a bad-address test that produces a DMA fault.
5. **SR-IOV**: virtual functions (study `hw/net/igb.c` in QEMU).
6. **Telemetry via hwmon**: expose `TEMP_MC` as a hwmon temperature sensor.
7. Port the user API to **io_uring passthrough** or add **dma-buf** export of BAR2.

## Interview questions this answers
- Explain a submission/completion model and the memory barriers it needs.
- How do you tell the device a job is ready, and how do you learn it finished, without MMIO reads?
- Why validate user offsets instead of passing DMA addresses?
- Prefetchable BARs and write-combining: when and why?
- How would you design a device's register map so that driver and hardware can't drift?
