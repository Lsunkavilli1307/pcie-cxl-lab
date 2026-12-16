/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * vaccel_uapi.h - user-space interface of the vaccel Linux driver (/dev/vaccelN).
 *
 * Memory model (the same idea GPU drivers use):
 *   - Each open file gets a private, DMA-able "host buffer" (VACCEL_HOSTBUF_SIZE).
 *     mmap() offset VACCEL_MMAP_HOSTBUF maps it into the process.
 *   - mmap() offset VACCEL_MMAP_DEVMEM maps the device memory (BAR2) directly.
 *   - Jobs never carry raw bus addresses. For host memory, src/dst are OFFSETS
 *     into the caller's host buffer; the driver checks bounds and translates
 *     them to DMA addresses. For device memory (VACCEL_JOB_*_DEV) they are
 *     offsets into BAR2. User space can therefore never make the device DMA
 *     into memory it does not own.
 */
#ifndef VACCEL_UAPI_H
#define VACCEL_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define VACCEL_HOSTBUF_SIZE     (4u << 20)          /* 4 MiB per open file */
#define VACCEL_MMAP_HOSTBUF     0x00000000ull
#define VACCEL_MMAP_DEVMEM      0x10000000ull

/* job flags (same bit values as the hardware descriptor flags) */
#define VACCEL_JOB_SRC_DEV      (1u << 0)
#define VACCEL_JOB_DST_DEV      (1u << 1)

struct vaccel_job {
	__u32 opcode;       /* enum vaccel_opcode (vaccel_hw.h) */
	__u32 flags;        /* VACCEL_JOB_* */
	__u64 src;          /* offset in host buffer or device memory */
	__u64 dst;
	__u32 len;
	__u32 arg;
	__u32 status;       /* out: enum vaccel_status */
	__u32 result;       /* out: e.g. CRC32 */
};

struct vaccel_submit {
	__u64 jobs;         /* user pointer to struct vaccel_job[count] */
	__u32 count;        /* 1..VACCEL_MAX_BATCH, all sent with ONE doorbell */
	__u32 timeout_ms;   /* 0 = driver default (2000 ms) */
	__u64 elapsed_ns;   /* out: doorbell -> completion interrupt */
};
#define VACCEL_MAX_BATCH        64

struct vaccel_info {
	__u32 id;
	__u32 version;
	__u32 caps;
	__u32 devmem_mb;
	__u32 ring_size;
	__u32 irq_mode;     /* 0 = INTx, 1 = MSI-X */
	__u32 completed;    /* device COMPLETED register */
	__u32 temp_mc;      /* telemetry: milli-degC */
	__u32 irqs_done;
	__u32 irqs_error;
	__u32 recoveries;   /* timeouts/AER/FLR recoveries performed */
	__u32 aer_events;   /* AER error_detected callbacks seen */
};

#define VACCEL_IOC_MAGIC        'V'
#define VACCEL_IOC_INFO         _IOR(VACCEL_IOC_MAGIC, 1, struct vaccel_info)
#define VACCEL_IOC_SUBMIT       _IOWR(VACCEL_IOC_MAGIC, 2, struct vaccel_submit)
#define VACCEL_IOC_INJECT       _IOW(VACCEL_IOC_MAGIC, 3, __u32)  /* VACCEL_INJ_* */
#define VACCEL_IOC_RESET        _IO(VACCEL_IOC_MAGIC, 4)          /* soft reset + re-init */

#endif
