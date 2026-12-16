/*
 * pci.c - enumeration and resource assignment, the job firmware (UEFI,
 * U-Boot, a BMC, or an SoC boot ROM) does before any OS runs.
 *
 * Algorithm (depth-first, like Linux and U-Boot):
 *   scan_bus(b):
 *     for dev 0..31, fn 0..7:
 *       read Vendor ID; 0xFFFF means "nobody here"
 *       size every BAR (write all-ones, read back), assign an address
 *       if it is a bridge:
 *         give it the next bus number, open bus range 0xFF temporarily,
 *         scan_bus(secondary)  <- recursion
 *         close subordinate to the last bus found below,
 *         program its memory windows to cover everything below it
 *       enable memory decoding and bus mastering
 */
#include "pci.h"

struct pci_func g_funcs[MAX_FUNCS];
int g_nfuncs;
uint8_t g_last_bus;

/* two simple bump allocators inside the host bridge's 32-bit window */
static uint64_t mem_cur  = VIRT_PCIE_MMIO_BASE;                 /* non-prefetchable */
static uint64_t pref_cur = VIRT_PCIE_MMIO_BASE + 0x10000000;    /* prefetchable */
static const uint64_t mem_end  = VIRT_PCIE_MMIO_BASE + 0x10000000;
static const uint64_t pref_end = VIRT_PCIE_MMIO_BASE + VIRT_PCIE_MMIO_SIZE;

#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((uint64_t)(a) - 1))
#define MB (1ull << 20)

uint8_t  cfg_r8(const struct pci_func *f, unsigned r)  { return mmio_r8(ecam_addr(f->bus, f->dev, f->fn, r)); }
uint16_t cfg_r16(const struct pci_func *f, unsigned r) { return mmio_r16(ecam_addr(f->bus, f->dev, f->fn, r)); }
uint32_t cfg_r32(const struct pci_func *f, unsigned r) { return mmio_r32(ecam_addr(f->bus, f->dev, f->fn, r)); }
void cfg_w8(const struct pci_func *f, unsigned r, uint8_t v)   { mmio_w8(ecam_addr(f->bus, f->dev, f->fn, r), v); }
void cfg_w16(const struct pci_func *f, unsigned r, uint16_t v) { mmio_w16(ecam_addr(f->bus, f->dev, f->fn, r), v); }
void cfg_w32(const struct pci_func *f, unsigned r, uint32_t v) { mmio_w32(ecam_addr(f->bus, f->dev, f->fn, r), v); }

/*
 * BAR sizing (lesson 02): write all-ones, read back. The device hard-wires
 * the low address bits to zero, so the read-back looks like 0xFFF00000 for
 * a 1 MiB BAR; size = ~(value & mask) + 1. Decoding must be off meanwhile,
 * otherwise the device would briefly claim address 0xFFF00000.
 */
static int size_and_assign_bars(struct pci_func *f)
{
	int nbars = f->hdr == 0 ? 6 : 2;
	uint16_t cmd = cfg_r16(f, PCI_COMMAND);

	cfg_w16(f, PCI_COMMAND, cmd & ~(PCI_CMD_MEM | PCI_CMD_IO));
	for (int i = 0; i < nbars; i++) {
		unsigned off = PCI_BAR0 + 4 * i;
		uint32_t orig = cfg_r32(f, off);
		struct pci_bar *b = &f->bar[i];

		cfg_w32(f, off, 0xffffffff);
		uint32_t lo = cfg_r32(f, off);
		cfg_w32(f, off, orig);
		if (!lo)
			continue;                   /* BAR not implemented */
		if (lo & 1) {                       /* I/O BAR: we do not assign I/O space */
			b->io = true;
			b->size = ~(lo & ~3u) + 1;
			continue;
		}
		b->is64 = ((lo >> 1) & 3) == 2;
		b->prefetch = lo & 8;
		uint64_t mask = lo & ~0xfull;
		if (b->is64) {
			uint32_t orig_hi = cfg_r32(f, off + 4);
			cfg_w32(f, off + 4, 0xffffffff);
			mask |= (uint64_t)cfg_r32(f, off + 4) << 32;
			cfg_w32(f, off + 4, orig_hi);
		} else {
			mask |= 0xffffffff00000000ull;
		}
		b->size = ~mask + 1;

		/* allocate: naturally aligned to its own size */
		uint64_t *cur = b->prefetch ? &pref_cur : &mem_cur;
		uint64_t end = b->prefetch ? pref_end : mem_end;
		uint64_t a = ALIGN_UP(*cur, b->size < 4096 ? 4096 : b->size);
		if (a + b->size > end) {
			printf("  !! out of MMIO space for " BDF_FMT " BAR%d\n", f->bus, f->dev, f->fn, i);
			return -1;
		}
		*cur = a + b->size;
		b->addr = a;
		cfg_w32(f, off, (uint32_t)a | (lo & 0xf));
		if (b->is64) {
			cfg_w32(f, off + 4, a >> 32);
			i++;                         /* the upper half used the next BAR slot */
		}
	}
	return 0;
}

static void set_bridge_windows(struct pci_func *f, uint64_t mlo, uint64_t mhi,
			       uint64_t plo, uint64_t phi)
{
	/* I/O window closed: base > limit */
	cfg_w8(f, PCI_IO_BASE, 0xf0);
	cfg_w8(f, PCI_IO_LIMIT, 0x00);

	/* memory window: bits 31:20 of base/limit live in bits 15:4 of the registers */
	if (mhi > mlo) {
		cfg_w16(f, PCI_MEM_BASE, (mlo >> 16) & 0xfff0);
		cfg_w16(f, PCI_MEM_LIMIT, ((mhi - 1) >> 16) & 0xfff0);
		f->mem_lo = mlo; f->mem_hi = mhi - 1;
	} else {
		cfg_w16(f, PCI_MEM_BASE, 0xfff0);
		cfg_w16(f, PCI_MEM_LIMIT, 0x0000);
	}
	if (phi > plo) {
		cfg_w16(f, PCI_PREF_BASE, ((plo >> 16) & 0xfff0) | 1);   /* 1 = 64-bit capable */
		cfg_w16(f, PCI_PREF_LIMIT, (((phi - 1) >> 16) & 0xfff0) | 1);
		cfg_w32(f, PCI_PREF_BASE_UP, plo >> 32);
		cfg_w32(f, PCI_PREF_LIMIT_UP, (phi - 1) >> 32);
		f->pref_lo = plo; f->pref_hi = phi - 1;
	} else {
		cfg_w16(f, PCI_PREF_BASE, 0xfff0);
		cfg_w16(f, PCI_PREF_LIMIT, 0x0000);
		cfg_w32(f, PCI_PREF_BASE_UP, 0);
		cfg_w32(f, PCI_PREF_LIMIT_UP, 0);
	}
}

static int scan_bus(uint8_t bus, int depth);

static int probe_function(uint8_t bus, uint8_t dev, uint8_t fn, int depth)
{
	struct pci_func tmp = { .bus = bus, .dev = dev, .fn = fn };

	uint16_t vendor = cfg_r16(&tmp, PCI_VENDOR_ID);
	if (vendor == 0xffff)
		return 0;                       /* master abort -> all ones -> empty slot */
	if (g_nfuncs >= MAX_FUNCS) {
		printf("  !! too many functions\n");
		return -1;
	}
	struct pci_func *f = &g_funcs[g_nfuncs++];
	*f = tmp;
	f->vendor = vendor;
	f->device = cfg_r16(f, PCI_DEVICE_ID);
	f->class_rev = cfg_r32(f, PCI_CLASS_REV);
	f->hdr = cfg_r8(f, PCI_HEADER_TYPE) & 0x7f;
	f->depth = depth;

	if (size_and_assign_bars(f))
		return -1;

	if (f->hdr == 1) {
		/* 1. bus numbers: open the range to 0xFF while we look below */
		f->secondary = ++g_last_bus;
		cfg_w8(f, PCI_PRIMARY_BUS, bus);
		cfg_w8(f, PCI_SECONDARY_BUS, f->secondary);
		cfg_w8(f, PCI_SUBORDINATE_BUS, 0xff);

		/* 2. windows start on a 1 MiB boundary (bridge window granularity) */
		mem_cur = ALIGN_UP(mem_cur, MB);
		pref_cur = ALIGN_UP(pref_cur, MB);
		uint64_t mlo = mem_cur, plo = pref_cur;

		/* the bridge must forward config cycles while we scan behind it */
		cfg_w16(f, PCI_COMMAND, cfg_r16(f, PCI_COMMAND) | PCI_CMD_MEM | PCI_CMD_MASTER);
		if (scan_bus(f->secondary, depth + 1))
			return -1;

		/* 3. close the bus range and the windows around what we found */
		f->subordinate = g_last_bus;
		cfg_w8(f, PCI_SUBORDINATE_BUS, f->subordinate);
		mem_cur = ALIGN_UP(mem_cur, MB);
		pref_cur = ALIGN_UP(pref_cur, MB);
		set_bridge_windows(f, mlo, mem_cur, plo, pref_cur);
	}
	/* endpoints get decoding + bus mastering enabled by their driver */
	if (f->hdr == 1)
		cfg_w16(f, PCI_COMMAND, cfg_r16(f, PCI_COMMAND) | PCI_CMD_MEM | PCI_CMD_MASTER);

	return (cfg_r8(f, PCI_HEADER_TYPE) & 0x80) ? 2 : 1;   /* 2 = multi-function */
}

static int scan_bus(uint8_t bus, int depth)
{
	for (uint8_t dev = 0; dev < 32; dev++) {
		int r = probe_function(bus, dev, 0, depth);
		if (r < 0)
			return -1;
		if (r == 2)
			for (uint8_t fn = 1; fn < 8; fn++)
				if (probe_function(bus, dev, fn, depth) < 0)
					return -1;
	}
	return 0;
}

int pci_enumerate(void)
{
	g_nfuncs = 0;
	g_last_bus = 0;
	if (scan_bus(0, 0))
		return -1;
	return g_nfuncs;
}

static const char *class_name(uint32_t cr)
{
	switch (cr >> 16) {
	case 0x0600: return "Host bridge";
	case 0x0604: return "PCI bridge";
	case 0x1200: return "Processing accelerator";
	case 0x00ff: return "Unclassified";
	case 0x0200: return "Ethernet";
	case 0x0108: return "NVMe";
	default:     return "Device";
	}
}

void pci_print_tree(void)
{
	for (int i = 0; i < g_nfuncs; i++) {
		struct pci_func *f = &g_funcs[i];

		for (int d = 0; d < f->depth; d++)
			printf("    ");
		printf(BDF_FMT " [%04x:%04x] %s", f->bus, f->dev, f->fn, f->vendor, f->device,
		       class_name(f->class_rev));
		if (f->hdr == 1)
			printf("  (buses %02x-%02x)", f->secondary, f->subordinate);
		printf("\n");
		for (int b = 0; b < 6; b++) {
			struct pci_bar *bar = &f->bar[b];
			if (!bar->size || bar->io)
				continue;
			for (int d = 0; d <= f->depth; d++)
				printf("    ");
			printf("BAR%d %08lx-%08lx %s%s (%lu KiB)\n", b, bar->addr, bar->addr + bar->size - 1,
			       bar->is64 ? "64-bit" : "32-bit", bar->prefetch ? " pref" : "", bar->size >> 10);
		}
		if (f->hdr == 1 && (f->mem_hi || f->pref_hi)) {
			for (int d = 0; d <= f->depth; d++)
				printf("    ");
			if (f->mem_hi)
				printf("mem window %08lx-%08lx  ", f->mem_lo, f->mem_hi);
			if (f->pref_hi)
				printf("pref window %08lx-%08lx", f->pref_lo, f->pref_hi);
			printf("\n");
		}
	}
}

unsigned pci_find_cap(const struct pci_func *f, uint8_t id)
{
	if (!(cfg_r16(f, PCI_STATUS) & PCI_STATUS_CAPLIST))
		return 0;
	unsigned p = cfg_r8(f, PCI_CAP_PTR) & ~3u;
	for (int guard = 0; p && guard < 48; guard++) {
		if (cfg_r8(f, p) == id)
			return p;
		p = cfg_r8(f, p + 1) & ~3u;
	}
	return 0;
}

void pci_print_caps(const struct pci_func *f)
{
	static const char *pcie_types[] = { "Endpoint", "Legacy EP", "?", "?", "Root Port",
		"Switch Upstream", "Switch Downstream", "PCIe-PCI bridge" };
	unsigned p = (cfg_r16(f, PCI_STATUS) & PCI_STATUS_CAPLIST) ? cfg_r8(f, PCI_CAP_PTR) & ~3u : 0;

	printf("  capabilities of " BDF_FMT ":\n", f->bus, f->dev, f->fn);
	for (int guard = 0; p && guard < 48; guard++) {
		uint8_t id = cfg_r8(f, p);
		printf("    @0x%02x id 0x%02x ", p, id);
		switch (id) {
		case PCI_CAP_ID_EXP: {
			uint16_t v = cfg_r16(f, p + 2);
			uint32_t lcap = cfg_r32(f, p + 0x0c);
			unsigned t = (v >> 4) & 0xf;
			printf("PCI Express, %s, max link Gen%u x%u", t < 8 ? pcie_types[t] : "?",
			       lcap & 0xf, (lcap >> 4) & 0x3f);
			break;
		}
		case PCI_CAP_ID_MSIX: {
			uint16_t mc = cfg_r16(f, p + 2);
			uint32_t tbl = cfg_r32(f, p + 4);
			printf("MSI-X, %u vectors, table in BAR%u at +0x%x", (mc & 0x7ff) + 1, tbl & 7, tbl & ~7u);
			break;
		}
		case PCI_CAP_ID_MSI:  printf("MSI"); break;
		case PCI_CAP_ID_PM:   printf("Power Management"); break;
		default:              printf("other"); break;
		}
		printf("\n");
		p = cfg_r8(f, p + 1) & ~3u;
	}
	/* extended capabilities (PCIe only): linked list starting at 0x100 */
	unsigned e = 0x100;
	for (int guard = 0; e && guard < 64; guard++) {
		uint32_t h = cfg_r32(f, e);
		if (!h || h == 0xffffffff)
			break;
		printf("    @0x%03x ext id 0x%04x %s\n", e, h & 0xffff,
		       (h & 0xffff) == 1 ? "Advanced Error Reporting" : "");
		e = h >> 20;
	}
}

struct pci_func *pci_find(uint16_t vendor, uint16_t device, int nth)
{
	for (int i = 0; i < g_nfuncs; i++)
		if (g_funcs[i].vendor == vendor && g_funcs[i].device == device && nth-- == 0)
			return &g_funcs[i];
	return NULL;
}
