// SPDX-License-Identifier: MIT
/*
 * pcicfg - a tiny "lspci -vvv" written from scratch.
 *
 *   pcicfg 0000:01:00.0
 *
 * Reads /sys/bus/pci/devices/<BDF>/config (the raw 4 KiB config space)
 * and decodes the header, BARs, the capability list (0x34) and the
 * extended capability list (0x100). Every offset used here is from the
 * PCI Local Bus / PCI Express Base specifications; see lesson 02.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint8_t cfg[4096];
static size_t cfglen;

static uint8_t  r8(unsigned o)  { return o < cfglen ? cfg[o] : 0xff; }
static uint16_t r16(unsigned o) { return r8(o) | r8(o + 1) << 8; }
static uint32_t r32(unsigned o) { return r16(o) | (uint32_t)r16(o + 2) << 16; }

static const char *cap_name(uint8_t id)
{
	switch (id) {
	case 0x01: return "Power Management";
	case 0x05: return "MSI";
	case 0x09: return "Vendor Specific";
	case 0x10: return "PCI Express";
	case 0x11: return "MSI-X";
	case 0x0d: return "Bridge Subsystem ID";
	default:   return "?";
	}
}

static const char *ecap_name(uint16_t id)
{
	switch (id) {
	case 0x0001: return "Advanced Error Reporting";
	case 0x0003: return "Device Serial Number";
	case 0x000b: return "Vendor Specific (VSEC)";
	case 0x000e: return "ARI";
	case 0x0010: return "SR-IOV";
	case 0x0023: return "Designated Vendor Specific (DVSEC)";
	default:     return "?";
	}
}

int main(int argc, char **argv)
{
	char path[256], rpath[256];
	FILE *f;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <domain:bus:dev.fn>\n", argv[0]);
		return 2;
	}
	snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/config", argv[1]);
	f = fopen(path, "rb");
	if (!f) {
		perror(path);
		return 1;
	}
	cfglen = fread(cfg, 1, sizeof(cfg), f);
	fclose(f);

	uint8_t hdr = r8(0x0e) & 0x7f;
	printf("%s: vendor %04x device %04x rev %02x class %06x header type %u%s\n",
	       argv[1], r16(0), r16(2), r8(8), r32(8) >> 8, hdr,
	       r8(0x0e) & 0x80 ? " (multi-function)" : "");
	uint16_t cmd = r16(4), st = r16(6);
	printf("  COMMAND 0x%04x: mem-decode %s, bus-master %s, INTx %s\n", cmd,
	       cmd & 2 ? "on" : "off", cmd & 4 ? "on" : "off", cmd & 0x400 ? "disabled" : "enabled");
	printf("  STATUS  0x%04x: cap-list %s\n", st, st & 0x10 ? "yes" : "no");

	/* BARs: type 0 has 6, type 1 (bridge) has 2. The *size* is not in config
	 * space as read here; the kernel learned it by writing all-ones (lesson 02). */
	snprintf(rpath, sizeof(rpath), "/sys/bus/pci/devices/%s/resource", argv[1]);
	FILE *rf = fopen(rpath, "r");
	int nbar = hdr == 0 ? 6 : 2;
	for (int i = 0; i < nbar; i++) {
		uint32_t bar = r32(0x10 + 4 * i);
		unsigned long long start = 0, end = 0, flags = 0;
		if (rf)
			if (fscanf(rf, "%llx %llx %llx", &start, &end, &flags) != 3)
				start = end = 0;
		if (!bar)
			continue;
		if (bar & 1) {
			printf("  BAR%d: I/O at 0x%x\n", i, bar & ~3u);
			continue;
		}
		int is64 = ((bar >> 1) & 3) == 2;
		uint64_t addr = bar & ~0xfu;
		if (is64)
			addr |= (uint64_t)r32(0x10 + 4 * (i + 1)) << 32;
		printf("  BAR%d: memory at 0x%llx, %s, %sprefetchable, size %llu KiB\n", i,
		       (unsigned long long)addr, is64 ? "64-bit" : "32-bit", bar & 8 ? "" : "non-",
		       end ? (end - start + 1) >> 10 : 0);
		if (is64) {
			i++;
			if (rf)
				if (fscanf(rf, "%llx %llx %llx", &start, &end, &flags) != 3)
				start = end = 0;
		}
	}
	if (rf)
		fclose(rf);
	if (r8(0x3d))
		printf("  interrupt pin INT%c, line %u\n", 'A' + r8(0x3d) - 1, r8(0x3c));

	/* standard capability list: pointer at 0x34, each entry {id, next} */
	if (st & 0x10) {
		unsigned p = r8(0x34) & ~3u, guard = 0;
		while (p && guard++ < 48) {
			uint8_t id = r8(p);
			printf("  cap @0x%02x: 0x%02x %s", p, id, cap_name(id));
			if (id == 0x10) {
				uint16_t pcie = r16(p + 2);
				uint32_t lcap = r32(p + 0x0c);
				uint16_t lsta = r16(p + 0x12);
				static const char *types[] = { "Endpoint", "Legacy EP", "?", "?", "Root Port",
					"Upstream Switch Port", "Downstream Switch Port", "PCIe-to-PCI bridge",
					"PCI-to-PCIe bridge", "RC Integrated EP", "RC Event Collector" };
				unsigned t = (pcie >> 4) & 0xf;
				printf(" v%u, type %s; link cap Gen%u x%u; link status Gen%u x%u",
				       pcie & 0xf, t < 11 ? types[t] : "?", lcap & 0xf, (lcap >> 4) & 0x3f,
				       lsta & 0xf, (lsta >> 4) & 0x3f);
				if (r32(p + 4) & (1u << 28))
					printf("; FLR capable");
			} else if (id == 0x11) {
				uint16_t mc = r16(p + 2);
				uint32_t tbl = r32(p + 4), pba = r32(p + 8);
				printf(" %u vectors, %s; table BAR%u+0x%x, PBA BAR%u+0x%x", (mc & 0x7ff) + 1,
				       mc & 0x8000 ? "enabled" : "disabled", tbl & 7, tbl & ~7u, pba & 7, pba & ~7u);
			} else if (id == 0x05) {
				printf(" %s", r16(p + 2) & 1 ? "enabled" : "disabled");
			}
			printf("\n");
			p = r8(p + 1) & ~3u;
		}
	}

	/* extended capabilities: start at 0x100, header {id:16, ver:4, next:12} */
	if (cfglen > 0x100 && r32(0x100) && r32(0x100) != 0xffffffffu) {
		unsigned p = 0x100, guard = 0;
		while (p && guard++ < 64) {
			uint32_t h = r32(p);
			printf("  ecap @0x%03x: 0x%04x %s v%u", p, h & 0xffff, ecap_name(h & 0xffff),
			       (h >> 16) & 0xf);
			if ((h & 0xffff) == 1)
				printf("; uncorrectable status 0x%08x mask 0x%08x severity 0x%08x;"
				       " correctable status 0x%08x", r32(p + 4), r32(p + 8), r32(p + 12),
				       r32(p + 16));
			if ((h & 0xffff) == 0x23)
				printf("; vendor 0x%04x DVSEC id 0x%04x", r16(p + 4), r16(p + 8));
			printf("\n");
			p = h >> 20;
		}
	}
	return 0;
}
