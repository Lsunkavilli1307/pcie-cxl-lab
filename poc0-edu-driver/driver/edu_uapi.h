/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/* ioctl interface of /dev/edu, shared by the driver and user/edu_test.c */
#ifndef EDU_UAPI_H
#define EDU_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>

struct edu_info {
	__u32 id;           /* BAR0+0x00: 0xRRrr00ed */
	__u32 liveness;     /* ~0x12345678 if the device is alive */
	__u32 irq_count;    /* interrupts handled so far */
	__u32 msi;          /* 1 = MSI in use, 0 = INTx */
};

struct edu_fact {
	__u32 n;
	__u32 result;
};

struct edu_dma_test {
	__u32 len;          /* bytes, 1..4096 */
	__u32 mismatches;   /* bytes that differ after the round trip */
};

#define EDU_IOC_MAGIC       'E'
#define EDU_IOC_INFO        _IOR(EDU_IOC_MAGIC, 1, struct edu_info)
#define EDU_IOC_FACTORIAL   _IOWR(EDU_IOC_MAGIC, 2, struct edu_fact)
#define EDU_IOC_DMA_TEST    _IOWR(EDU_IOC_MAGIC, 3, struct edu_dma_test)

#endif
