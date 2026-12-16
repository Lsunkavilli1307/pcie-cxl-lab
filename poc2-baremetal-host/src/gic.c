/*
 * gic.c - just enough GICv2 + GICv2m to receive MSI-X interrupts.
 *
 * MSI recap (lesson 04): the device sends a memory WRITE of `data` to
 * `address`. On QEMU virt that address is the GICv2m "MSI_SETSPI_NS"
 * register; the value written is the interrupt ID to raise. The GIC then
 * interrupts the CPU like any wired interrupt.
 */
#include "bm.h"

#define GICD_CTLR       0x000
#define GICD_ISENABLER  0x100
#define GICD_IPRIORITYR 0x400
#define GICD_ITARGETSR  0x800
#define GICD_ICFGR      0xC00
#define GICC_CTLR       0x000
#define GICC_PMR        0x004
#define GICC_IAR        0x00C
#define GICC_EOIR       0x010
#define V2M_MSI_TYPER   0x008
#define V2M_MSI_SETSPI  0x040

#define MAX_INTID 256
static struct { irq_fn fn; void *arg; } handlers[MAX_INTID];

void gic_init(void)
{
	mmio_w32(VIRT_GICD_BASE + GICD_CTLR, 1);        /* distributor on */
	mmio_w32(VIRT_GICC_BASE + GICC_PMR, 0xff);      /* accept all priorities */
	mmio_w32(VIRT_GICC_BASE + GICC_CTLR, 1);        /* CPU interface on */
}

void gic_enable_spi(unsigned id, irq_fn fn, void *arg)
{
	handlers[id].fn = fn;
	handlers[id].arg = arg;
	mmio_w8(VIRT_GICD_BASE + GICD_IPRIORITYR + id, 0xa0);
	mmio_w8(VIRT_GICD_BASE + GICD_ITARGETSR + id, 0x01);           /* CPU0 */
	uint32_t cfg = mmio_r32(VIRT_GICD_BASE + GICD_ICFGR + 4 * (id / 16));
	cfg |= 2u << (2 * (id % 16));                                   /* edge-triggered */
	mmio_w32(VIRT_GICD_BASE + GICD_ICFGR + 4 * (id / 16), cfg);
	mmio_w32(VIRT_GICD_BASE + GICD_ISENABLER + 4 * (id / 32), 1u << (id % 32));
}

void irq_enable(void)
{
	__asm__ volatile("msr daifclr, #2" ::: "memory");
}

/* Address/data a device must write to raise MSI number `index` */
bool gicv2m_msi(unsigned index, uint64_t *addr, uint32_t *data, unsigned *intid)
{
	uint32_t typer = mmio_r32(VIRT_GICV2M_BASE + V2M_MSI_TYPER);
	unsigned base = (typer >> 16) & 0x3ff, count = typer & 0x3ff;

	if (index >= count)
		return false;
	*addr = VIRT_GICV2M_BASE + V2M_MSI_SETSPI;
	*data = base + index;
	*intid = base + index;
	return true;
}

/* called from the vector table (start.S) */
void exception_handler(unsigned kind, uint64_t esr, uint64_t elr, uint64_t far)
{
	if (kind == 5) {        /* IRQ from EL1h */
		uint32_t iar = mmio_r32(VIRT_GICC_BASE + GICC_IAR);
		unsigned id = iar & 0x3ff;

		if (id < MAX_INTID && handlers[id].fn)
			handlers[id].fn(id, handlers[id].arg);
		mmio_w32(VIRT_GICC_BASE + GICC_EOIR, iar);
		return;
	}
	printf("\n*** unexpected exception %u: ESR 0x%lx ELR 0x%lx FAR 0x%lx\n", kind, esr, elr, far);
	extern void semihost_exit(int);
	semihost_exit(99);
}
