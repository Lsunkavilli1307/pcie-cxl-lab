# vaccel hardware programming specification, v1.0

The authoritative machine-readable version is `include/vaccel_hw.h`; this document
explains the behaviour. All registers are 32-bit, little-endian, 4-byte aligned accesses only.

## 1. Identification
| Field | Value |
|---|---|
| Vendor / Device | 0x1234 / 0xACC1 |
| Class code | 0x120000 (processing accelerator) |
| Revision | 0x01 |

## 2. BARs
| BAR | Type | Size | Content |
|---|---|---|---|
| 0 | 32-bit memory, non-prefetchable | 4 KiB | registers |
| 2 | 64-bit memory, prefetchable | `devmem_mb` MiB (default 16) | device memory |
| 4 | 64-bit memory | 4 KiB | MSI-X table (2 entries) + PBA at +0x800 |

## 3. Capabilities
PCI Express endpoint (0x80, FLR capable), MSI-X (0x40, 2 vectors), AER (extended, 0x100).
INTA# is used when MSI-X is disabled.

## 4. Registers (BAR0)
| Off | Name | Access | Description |
|---|---|---|---|
| 0x000 | ID | RO | 0x43434156 ("VACC") |
| 0x004 | VERSION | RO | major<<16 \| minor |
| 0x008 | CAPS | RO | bit0 MSI-X, bit1 AER, bit2 FLR, bit3 64-bit DMA |
| 0x00C | SCRATCH | RW | reads back the bitwise inverse of the last write |
| 0x010 | CTRL | RW | bit0 ENABLE (process the ring), bit1 RESET (self-clearing soft reset; ignores other bits) |
| 0x014 | STATUS | RO | bit0 READY, bit1 BUSY, bit2 HALTED (needs RESET) |
| 0x018 | IRQ_STATUS | RW1C | bit0 DONE, bit1 ERROR |
| 0x01C | IRQ_MASK | RW | 1 = cause enabled |
| 0x020/0x024 | RING_BASE_LO/HI | RW | host bus address of the ring; low 6 bits ignored |
| 0x028 | RING_SIZE | RW | entries, power of two, 2..4096; writing resets HEAD and TAIL |
| 0x02C | RING_HEAD | RO | next descriptor the device will fetch |
| 0x030 | RING_TAIL | RW | **doorbell**: one past the last valid descriptor |
| 0x034/0x038 | FENCE_LO/HI | RW | host address for completion-count write-back; 0 = disabled |
| 0x03C | COMPLETED | RO | descriptors completed since reset (wraps) |
| 0x040 | ERR_CODE | RO | last non-OK descriptor status |
| 0x044 | DEVMEM_SIZE | RO | BAR2 size in MiB |
| 0x048 | TEMP_MC | RO | modelled die temperature, milli-degC |
| 0x060 | ERR_INJECT | WO | 1 hang, 2 AER correctable (Bad TLP), 3 AER non-fatal (Completer Abort), 4 AER fatal (Malformed TLP; also halts) |

## 5. Descriptor (64 bytes)
| Off | Field | Description |
|---|---|---|
| 0x00 | opcode | 0 NOP, 1 COPY, 2 FILL (32-bit pattern = arg), 3 CRC32 (IEEE, result), 4 SCALE (u32 × arg) |
| 0x04 | flags | bit0 SRC_DEV, bit1 DST_DEV (address is a BAR2 offset), bit2 IRQ (raise DONE after this descriptor) |
| 0x08 | src | host bus address or device-memory offset |
| 0x10 | dst | host bus address or device-memory offset |
| 0x18 | len | bytes, ≤ 4 MiB; multiple of 4 for FILL and SCALE |
| 0x1C | arg | opcode argument |
| 0x20 | cookie | ignored by the device |
| 0x28 | status | **written by device**: 1 OK, 2 BAD_OP, 3 DMA_ERR, 4 BOUNDS, 5 BAD_LEN |
| 0x2C | result | **written by device** (CRC32) |

## 6. Operation
1. Driver: RESET, program RING_BASE, RING_SIZE, FENCE, IRQ_MASK, set CTRL.ENABLE, set
   COMMAND.BusMaster in config space.
2. Driver writes descriptors at TAIL, then writes the new TAIL (doorbell).
3. Device (after `latency_ns`) processes up to 64 descriptors per batch from HEAD: fetch,
   execute, write status/result, advance HEAD, increment COMPLETED.
4. After each batch it writes COMPLETED to FENCE (if set), then raises DONE if any
   processed descriptor had the IRQ flag, ERROR if any failed.
5. A descriptor that cannot be fetched halts the device (STATUS.HALTED, ERROR raised).
6. The device does nothing while ENABLE is clear, HALTED is set, or bus mastering is off.

## 7. Interrupts
MSI-X vector 0 = DONE, vector 1 = ERROR; edge, one message per newly raised cause.
Without MSI-X, INTA# is asserted while `IRQ_STATUS & IRQ_MASK` is non-zero (level).

## 8. Reset
CTRL.RESET: engine state and registers to defaults (device memory preserved).
FLR / hot reset / power-on: same plus SCRATCH and MSI-X state.
