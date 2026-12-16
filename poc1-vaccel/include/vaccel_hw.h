/* SPDX-License-Identifier: MIT */
/*
 * vaccel_hw.h - Hardware interface of the "vaccel" virtual PCIe accelerator.
 *
 * This header is the single source of truth for the device's programming
 * model. It is shared, unchanged, by:
 *   - the QEMU device model        (poc1-vaccel/qemu/vaccel.c)
 *   - the Linux kernel driver      (poc1-vaccel/driver/vaccel_drv.c)
 *   - the bare-metal host stack    (poc2-baremetal-host/)
 *
 * In a real silicon team this file would be generated from the register
 * description (IP-XACT / SystemRDL) so hardware and software never disagree.
 *
 * All multi-byte values are little-endian.
 */
#ifndef VACCEL_HW_H
#define VACCEL_HW_H

#if defined(__KERNEL__)
#include <linux/types.h>
typedef u32 vacc_u32;
typedef u64 vacc_u64;
#else
#include <stdint.h>
typedef uint32_t vacc_u32;
typedef uint64_t vacc_u64;
#endif

/* ---------------------------------------------------------------- IDs */
#define VACCEL_VENDOR_ID        0x1234  /* QEMU "test" vendor, like edu */
#define VACCEL_DEVICE_ID        0xacc1
#define VACCEL_CLASS_CODE       0x1200  /* Processing accelerator */
#define VACCEL_REVISION         0x01

/* ---------------------------------------------------------------- BARs */
#define VACCEL_BAR_REGS         0       /* 4 KiB MMIO registers, 32-bit */
#define VACCEL_BAR_DEVMEM       2       /* device memory ("VRAM"), 64-bit prefetchable */
#define VACCEL_BAR_MSIX         4       /* MSI-X table + PBA, 64-bit */
#define VACCEL_REGS_SIZE        0x1000

/* ------------------------------------------------- BAR0 register map */
#define VACCEL_REG_ID           0x000   /* RO  'VACC' = 0x43434156 */
#define VACCEL_REG_VERSION      0x004   /* RO  major<<16 | minor */
#define VACCEL_REG_CAPS         0x008   /* RO  capability bits, see below */
#define VACCEL_REG_SCRATCH      0x00C   /* RW  liveness: reads back ~value */
#define VACCEL_REG_CTRL         0x010   /* RW  control */
#define VACCEL_REG_STATUS       0x014   /* RO  status */
#define VACCEL_REG_IRQ_STATUS   0x018   /* RW1C pending interrupt causes */
#define VACCEL_REG_IRQ_MASK     0x01C   /* RW  1 = cause enabled */
#define VACCEL_REG_RING_BASE_LO 0x020   /* RW  command ring DMA address */
#define VACCEL_REG_RING_BASE_HI 0x024
#define VACCEL_REG_RING_SIZE    0x028   /* RW  entries, power of 2, 2..4096 */
#define VACCEL_REG_RING_HEAD    0x02C   /* RO  device consumer index */
#define VACCEL_REG_RING_TAIL    0x030   /* RW  DOORBELL: driver producer index */
#define VACCEL_REG_FENCE_LO     0x034   /* RW  host address for completion count writeback (0 = off) */
#define VACCEL_REG_FENCE_HI     0x038
#define VACCEL_REG_COMPLETED    0x03C   /* RO  total descriptors completed (wraps) */
#define VACCEL_REG_ERR_CODE     0x040   /* RO  last error status code */
#define VACCEL_REG_DEVMEM_SIZE  0x044   /* RO  size of BAR2 in MiB */
#define VACCEL_REG_TEMP_MC      0x048   /* RO  fake die temperature, milli-degC (telemetry) */
#define VACCEL_REG_ERR_INJECT   0x060   /* WO  fault injection, see VACCEL_INJ_* */

#define VACCEL_ID_VALUE         0x43434156u   /* "VACC" in little-endian ASCII */
#define VACCEL_VERSION_VALUE    0x00010000u   /* 1.0 */

/* CAPS */
#define VACCEL_CAPS_MSIX        (1u << 0)
#define VACCEL_CAPS_AER         (1u << 1)
#define VACCEL_CAPS_FLR         (1u << 2)
#define VACCEL_CAPS_DMA64       (1u << 3)

/* CTRL */
#define VACCEL_CTRL_ENABLE      (1u << 0)     /* process the ring */
#define VACCEL_CTRL_RESET       (1u << 1)     /* self-clearing soft reset */

/* STATUS */
#define VACCEL_STATUS_READY     (1u << 0)
#define VACCEL_STATUS_BUSY      (1u << 1)
#define VACCEL_STATUS_HALTED    (1u << 2)     /* fatal device error / hang: needs reset */

/* IRQ causes (IRQ_STATUS / IRQ_MASK) */
#define VACCEL_IRQ_DONE         (1u << 0)     /* one or more descriptors completed */
#define VACCEL_IRQ_ERROR        (1u << 1)     /* descriptor failed or device halted */

/* MSI-X vectors */
#define VACCEL_MSIX_VEC_DONE    0
#define VACCEL_MSIX_VEC_ERROR   1
#define VACCEL_MSIX_NVEC        2

/* Fault injection values (write to ERR_INJECT) */
#define VACCEL_INJ_HANG         1   /* device stops: STATUS.HALTED, no completions */
#define VACCEL_INJ_AER_CORR     2   /* report correctable error (Bad TLP) via AER */
#define VACCEL_INJ_AER_NONFATAL 3   /* report uncorrectable non-fatal (Completer Abort) */
#define VACCEL_INJ_AER_FATAL    4   /* report uncorrectable fatal (Malformed TLP) */

/* ------------------------------------------------ command descriptor */
#define VACCEL_DESC_SIZE        64
#define VACCEL_MAX_XFER         (4u << 20)    /* 4 MiB per descriptor */

enum vaccel_opcode {
	VACCEL_OP_NOP    = 0,   /* just complete */
	VACCEL_OP_COPY   = 1,   /* dst[0..len) = src[0..len) */
	VACCEL_OP_FILL   = 2,   /* dst[0..len) = 32-bit pattern 'arg' */
	VACCEL_OP_CRC32  = 3,   /* result = crc32(src[0..len)) (IEEE, like zlib) */
	VACCEL_OP_SCALE  = 4,   /* dst[i] = src[i] * arg, for u32 elements ("compute kernel") */
};

/* descriptor flags: where src/dst live */
#define VACCEL_F_SRC_DEV        (1u << 0)     /* src is an offset into device memory (BAR2) */
#define VACCEL_F_DST_DEV        (1u << 1)     /* dst is an offset into device memory (BAR2) */
#define VACCEL_F_IRQ            (1u << 2)     /* raise DONE interrupt after this descriptor */

/* completion status written back by the device into desc.status */
enum vaccel_status {
	VACCEL_ST_PENDING   = 0,    /* driver writes 0 before ringing doorbell */
	VACCEL_ST_OK        = 1,
	VACCEL_ST_BAD_OP    = 2,
	VACCEL_ST_DMA_ERR   = 3,
	VACCEL_ST_BOUNDS    = 4,    /* device-memory offset out of range */
	VACCEL_ST_BAD_LEN   = 5,
};

struct vaccel_desc {
	vacc_u32 opcode;    /* 0x00 */
	vacc_u32 flags;     /* 0x04 */
	vacc_u64 src;       /* 0x08 host DMA address or devmem offset */
	vacc_u64 dst;       /* 0x10 host DMA address or devmem offset */
	vacc_u32 len;       /* 0x18 bytes */
	vacc_u32 arg;       /* 0x1C opcode argument */
	vacc_u64 cookie;    /* 0x20 opaque for the driver */
	vacc_u32 status;    /* 0x28 written by device */
	vacc_u32 result;    /* 0x2C written by device (e.g. CRC32) */
	vacc_u32 rsvd[4];   /* 0x30 */
};

#define VACCEL_DESC_STATUS_OFF  0x28

#endif /* VACCEL_HW_H */
