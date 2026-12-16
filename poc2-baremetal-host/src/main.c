/*
 * main.c - bare-metal PCIe host: enumerate the hierarchy, then drive the
 * vaccel device (POC 1) with no operating system: polled DMA jobs first,
 * then MSI-X interrupts routed through the GICv2m.
 */
#include "pci.h"
#include "vaccel_hw.h"

extern uint8_t __dma_start[], __dma_end[];

/* DMA memory layout (identity mapped: CPU address == bus address) */
#define RING_ENTRIES 64
static struct vaccel_desc *ring;
static volatile uint32_t *fence;
static uint8_t *buf_a, *buf_b;
#define BUF_SIZE (1u << 20)

static uintptr_t regs;          /* BAR0 */
static uintptr_t devmem;        /* BAR2 */
static uint32_t tail, submitted;
static volatile unsigned irq_done_count;

/*
 * Sleep until an interrupt has changed *counter. IRQs are masked while we
 * check, so an interrupt arriving between the check and WFI is not lost:
 * WFI still wakes up for a pending-but-masked interrupt, and it is taken
 * as soon as we unmask. (Classic lost-wakeup race, solved the firmware way.)
 */
static void wait_for_irq(volatile unsigned *counter, unsigned seen)
{
	__asm__ volatile("msr daifset, #2" ::: "memory");
	if (*counter == seen)
		__asm__ volatile("wfi");
	__asm__ volatile("msr daifclr, #2" ::: "memory");
}

static inline uint32_t vr(uint32_t r) { return mmio_r32(regs + r); }
static inline void vw(uint32_t r, uint32_t v) { mmio_w32(regs + r, v); }

static void vaccel_hw_init(void)
{
	vw(VACCEL_REG_CTRL, VACCEL_CTRL_RESET);
	tail = submitted = 0;
	*fence = 0;
	vw(VACCEL_REG_RING_BASE_LO, (uint32_t)(uintptr_t)ring);
	vw(VACCEL_REG_RING_BASE_HI, (uint64_t)(uintptr_t)ring >> 32);
	vw(VACCEL_REG_RING_SIZE, RING_ENTRIES);
	vw(VACCEL_REG_FENCE_LO, (uint32_t)(uintptr_t)fence);
	vw(VACCEL_REG_FENCE_HI, (uint64_t)(uintptr_t)fence >> 32);
	vw(VACCEL_REG_IRQ_STATUS, ~0u);
	vw(VACCEL_REG_IRQ_MASK, VACCEL_IRQ_DONE | VACCEL_IRQ_ERROR);
	vw(VACCEL_REG_CTRL, VACCEL_CTRL_ENABLE);
}

/* submit one job, then either poll the fence or sleep until the MSI-X arrives */
static int run_job(uint32_t op, uint32_t flags, uint64_t src, uint64_t dst,
		   uint32_t len, uint32_t arg, bool use_irq, uint32_t *result)
{
	struct vaccel_desc *d = &ring[tail];
	unsigned irqs_before = irq_done_count;

	memset(d, 0, sizeof(*d));
	d->opcode = op;
	d->flags = flags | (use_irq ? VACCEL_F_IRQ : 0);
	d->src = src;
	d->dst = dst;
	d->len = len;
	d->arg = arg;
	tail = (tail + 1) % RING_ENTRIES;
	submitted++;

	dsb();                                  /* descriptor in memory before doorbell */
	vw(VACCEL_REG_RING_TAIL, tail);

	uint64_t t0 = timer_now_us();
	while ((int32_t)(*fence - submitted) < 0) {
		if (use_irq)
			wait_for_irq(&irq_done_count, irqs_before);
		if (timer_now_us() - t0 > 1000000) {
			printf("  job timeout: status 0x%x head %u\n", vr(VACCEL_REG_STATUS),
			       vr(VACCEL_REG_RING_HEAD));
			return -1;
		}
	}
	if (use_irq) {
		t0 = timer_now_us();                    /* fence may land just before the MSI */
		while (irq_done_count == irqs_before && timer_now_us() - t0 < 1000000)
			wait_for_irq(&irq_done_count, irqs_before);
	}
	if (result)
		*result = d->result;
	return d->status == VACCEL_ST_OK ? 0 : -(int)d->status;
}

static void vaccel_msix_handler(unsigned intid, void *arg)
{
	vw(VACCEL_REG_IRQ_STATUS, VACCEL_IRQ_DONE);
	irq_done_count++;
}

static int setup_msix(struct pci_func *f)
{
	unsigned cap = pci_find_cap(f, PCI_CAP_ID_MSIX);
	uint64_t addr;
	uint32_t data;
	unsigned intid;

	if (!cap || !gicv2m_msi(0, &addr, &data, &intid))
		return -1;
	uint32_t tbl = cfg_r32(f, cap + 4);
	struct pci_bar *bar = &f->bar[tbl & 7];
	uintptr_t entry = bar->addr + (tbl & ~7u) + VACCEL_MSIX_VEC_DONE * 16;

	printf("  MSI-X table at BAR%u+0x%x -> %08lx; vector 0 => write 0x%x to 0x%lx (GIC INTID %u)\n",
	       tbl & 7, tbl & ~7u, entry, data, addr, intid);

	/* Function Mask on while we program the table (spec-recommended order) */
	uint16_t mc = cfg_r16(f, cap + 2);
	cfg_w16(f, cap + 2, mc | 0x8000 | 0x4000);
	mmio_w32(entry + 0, (uint32_t)addr);            /* Message Address low */
	mmio_w32(entry + 4, addr >> 32);                /* Message Address high */
	mmio_w32(entry + 8, data);                      /* Message Data */
	mmio_w32(entry + 12, 0);                        /* Vector Control: unmasked */
	cfg_w16(f, cap + 2, (mc | 0x8000) & ~0x4000);   /* enable, function unmasked */

	gic_enable_spi(intid, vaccel_msix_handler, NULL);
	return 0;
}

static void test_vaccel(struct pci_func *f)
{
	uint32_t crc;

	printf("\n=== driving vaccel at " BDF_FMT " without an OS ===\n", f->bus, f->dev, f->fn);
	pci_print_caps(f);
	regs = f->bar[VACCEL_BAR_REGS].addr;
	devmem = f->bar[VACCEL_BAR_DEVMEM].addr;
	cfg_w16(f, PCI_COMMAND, cfg_r16(f, PCI_COMMAND) | PCI_CMD_MEM | PCI_CMD_MASTER | PCI_CMD_INTX_DIS);

	CHECK(vr(VACCEL_REG_ID) == VACCEL_ID_VALUE, "BAR0 ID register reads 0x%08x ('VACC')", vr(VACCEL_REG_ID));
	vw(VACCEL_REG_SCRATCH, 0x0badf00d);
	CHECK(vr(VACCEL_REG_SCRATCH) == ~0x0badf00du, "scratch register inverts (MMIO write+read path)");
	CHECK(f->bar[VACCEL_BAR_DEVMEM].size == (uint64_t)vr(VACCEL_REG_DEVMEM_SIZE) << 20,
	      "BAR2 size from sizing (%lu MiB) matches DEVMEM_SIZE register",
	      f->bar[VACCEL_BAR_DEVMEM].size >> 20);

	/* place ring/fence/buffers in our DMA region */
	ring = (struct vaccel_desc *)__dma_start;
	fence = (volatile uint32_t *)(__dma_start + 0x1000);
	buf_a = __dma_start + 0x100000;
	buf_b = __dma_start + 0x200000;
	vaccel_hw_init();

	/* --- polled mode --- */
	CHECK(run_job(VACCEL_OP_NOP, 0, 0, 0, 0, 0, false, NULL) == 0, "polled NOP");

	for (uint32_t i = 0; i < 65536; i++)
		buf_a[i] = (uint8_t)(i * 13 + 1);
	CHECK(run_job(VACCEL_OP_COPY, VACCEL_F_DST_DEV, (uintptr_t)buf_a, 0, 65536, 0, false, NULL) == 0 &&
	      memcmp((void *)devmem, buf_a, 65536) == 0,
	      "polled DMA host->device 64 KiB, verified by reading BAR2");
	memset(buf_b, 0, 65536);
	CHECK(run_job(VACCEL_OP_COPY, VACCEL_F_SRC_DEV, 0, (uintptr_t)buf_b, 65536, 0, false, NULL) == 0 &&
	      memcmp(buf_a, buf_b, 65536) == 0, "polled DMA device->host 64 KiB matches");
	CHECK(run_job(VACCEL_OP_CRC32, 0, (uintptr_t)buf_a, 0, 65536, 0, false, &crc) == 0 &&
	      crc == crc32_sw(buf_a, 65536), "device CRC32 0x%08x == CPU CRC32", crc);

	/* --- interrupt mode: MSI-X through GICv2m --- */
	gic_init();
	CHECK(setup_msix(f) == 0, "MSI-X vector 0 programmed to GICv2m doorbell");
	irq_enable();
	uint64_t t0 = timer_now_us();
	int ok = 1;
	for (int i = 0; i < 50 && ok; i++)
		ok = run_job(VACCEL_OP_FILL, 0, 0, (uintptr_t)buf_b, 4096, 0x11110000u + i, true, NULL) == 0 &&
		     *(uint32_t *)(buf_b + 4092) == 0x11110000u + i;
	uint64_t us = timer_now_us() - t0;
	CHECK(ok && irq_done_count == 50, "50 jobs completed by MSI-X interrupt (%u IRQs, avg %lu us/job)",
	      irq_done_count, us / 50);
	CHECK(vr(VACCEL_REG_COMPLETED) == submitted, "device COMPLETED register (%u) == jobs submitted (%u)",
	      vr(VACCEL_REG_COMPLETED), submitted);
}

int main(void)
{
	uart_init();
	printf("\n=== bare-metal PCIe host (AArch64, QEMU virt), ECAM at 0x%lx ===\n",
	       (unsigned long)VIRT_PCIE_ECAM_BASE);

	int n = pci_enumerate();
	CHECK(n > 0, "enumeration found %d functions on %u buses", n, g_last_bus + 1);
	printf("\n--- topology ---\n");
	pci_print_tree();
	printf("\n");

	/* sanity checks on what enumeration produced */
	int bridges = 0, ok_windows = 1;
	for (int i = 0; i < g_nfuncs; i++) {
		struct pci_func *b = &g_funcs[i];
		if (b->hdr != 1)
			continue;
		bridges++;
		/* every device below this bridge must sit inside its bus range and windows */
		for (int j = 0; j < g_nfuncs; j++) {
			struct pci_func *c = &g_funcs[j];
			if (c->bus < b->secondary || c->bus > b->subordinate)
				continue;
			for (int k = 0; k < 6; k++) {
				struct pci_bar *bar = &c->bar[k];
				if (!bar->size || bar->io)
					continue;
				bool in_mem = bar->addr >= b->mem_lo && bar->addr + bar->size - 1 <= b->mem_hi;
				bool in_pref = bar->addr >= b->pref_lo && bar->addr + bar->size - 1 <= b->pref_hi;
				if (!(in_mem || in_pref)) {
					ok_windows = 0;
					printf("  BAR%d of " BDF_FMT " outside windows of bridge " BDF_FMT "\n",
					       k, c->bus, c->dev, c->fn, b->bus, b->dev, b->fn);
				}
			}
		}
	}
	CHECK(bridges >= 3, "found %d bridges (root ports + switch ports)", bridges);
	CHECK(ok_windows, "every BAR lies inside the windows of all bridges above it");

	/* read back a BAR through a two-level bridge path to prove routing works */
	struct pci_func *edu = pci_find(0x1234, 0x11e8, 0);
	if (edu) {
		cfg_w16(edu, PCI_COMMAND, cfg_r16(edu, PCI_COMMAND) | PCI_CMD_MEM);
		uint32_t id = mmio_r32(edu->bar[0].addr);
		CHECK((id & 0xff) == 0xed, "edu behind the switch answers MMIO at 0x%lx (id 0x%08x)",
		      edu->bar[0].addr, id);
	} else {
		CHECK(0, "edu device not found behind switch");
	}

	struct pci_func *acc = pci_find(VACCEL_VENDOR_ID, VACCEL_DEVICE_ID, 0);
	if (acc)
		test_vaccel(acc);
	else
		CHECK(0, "vaccel not found");

	printf("\n%s: %d failure(s)\n", g_fails ? "POC2 TESTS FAILED" : "POC2 ALL TESTS PASSED", g_fails);
	return g_fails ? 1 : 0;
}
