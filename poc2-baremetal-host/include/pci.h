/* pci.h - bare-metal PCIe host stack: config access, enumeration, resources */
#ifndef PCI_H
#define PCI_H

#include "bm.h"

/* config space offsets (type 0 and type 1 headers) */
#define PCI_VENDOR_ID       0x00
#define PCI_DEVICE_ID       0x02
#define PCI_COMMAND         0x04
#define   PCI_CMD_IO            0x0001
#define   PCI_CMD_MEM           0x0002
#define   PCI_CMD_MASTER        0x0004
#define   PCI_CMD_INTX_DIS      0x0400
#define PCI_STATUS          0x06
#define   PCI_STATUS_CAPLIST    0x0010
#define PCI_CLASS_REV       0x08
#define PCI_HEADER_TYPE     0x0e
#define PCI_BAR0            0x10
#define PCI_CAP_PTR         0x34
#define PCI_INT_PIN         0x3d
/* type 1 (bridge) */
#define PCI_PRIMARY_BUS     0x18
#define PCI_SECONDARY_BUS   0x19
#define PCI_SUBORDINATE_BUS 0x1a
#define PCI_IO_BASE         0x1c
#define PCI_IO_LIMIT        0x1d
#define PCI_MEM_BASE        0x20
#define PCI_MEM_LIMIT       0x22
#define PCI_PREF_BASE       0x24
#define PCI_PREF_LIMIT      0x26
#define PCI_PREF_BASE_UP    0x28
#define PCI_PREF_LIMIT_UP   0x2c
#define PCI_BRIDGE_CTL      0x3e

#define PCI_CAP_ID_PM       0x01
#define PCI_CAP_ID_MSI      0x05
#define PCI_CAP_ID_EXP      0x10
#define PCI_CAP_ID_MSIX     0x11

/* ECAM: every function's 4 KiB config space is plain memory at this address */
static inline uintptr_t ecam_addr(unsigned bus, unsigned dev, unsigned fn, unsigned reg)
{
	return VIRT_PCIE_ECAM_BASE | (uintptr_t)bus << 20 | dev << 15 | fn << 12 | reg;
}
#define BDF_FMT "%02x:%02x.%u"

#define MAX_FUNCS 32

struct pci_bar {
	uint64_t addr, size;
	bool is64, prefetch, io;
};

struct pci_func {
	uint8_t bus, dev, fn;
	uint16_t vendor, device;
	uint32_t class_rev;
	uint8_t hdr;                /* 0 = endpoint, 1 = bridge */
	uint8_t depth;              /* for the tree printout */
	uint8_t secondary, subordinate;
	struct pci_bar bar[6];
	uint64_t mem_lo, mem_hi, pref_lo, pref_hi;  /* bridge windows (0/0 = closed) */
};

uint8_t  cfg_r8(const struct pci_func *f, unsigned reg);
uint16_t cfg_r16(const struct pci_func *f, unsigned reg);
uint32_t cfg_r32(const struct pci_func *f, unsigned reg);
void cfg_w8(const struct pci_func *f, unsigned reg, uint8_t v);
void cfg_w16(const struct pci_func *f, unsigned reg, uint16_t v);
void cfg_w32(const struct pci_func *f, unsigned reg, uint32_t v);

int  pci_enumerate(void);                     /* returns number of functions found */
void pci_print_tree(void);
void pci_print_caps(const struct pci_func *f);
unsigned pci_find_cap(const struct pci_func *f, uint8_t id);
struct pci_func *pci_find(uint16_t vendor, uint16_t device, int nth);
extern struct pci_func g_funcs[MAX_FUNCS];
extern int g_nfuncs;
extern uint8_t g_last_bus;

#endif
