/* bm.h - common helpers for the bare-metal PCIe host stack (AArch64, QEMU virt) */
#ifndef BM_H
#define BM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ------------------------------------------------ QEMU virt memory map */
#define VIRT_GICD_BASE      0x08000000ul
#define VIRT_GICC_BASE      0x08010000ul
#define VIRT_GICV2M_BASE    0x08020000ul
#define VIRT_UART0_BASE     0x09000000ul
#define VIRT_PCIE_MMIO_BASE 0x10000000ul    /* 32-bit MMIO window for BARs */
#define VIRT_PCIE_MMIO_SIZE 0x2eff0000ul
#define VIRT_PCIE_ECAM_BASE 0x3f000000ul    /* with -M virt,highmem=off */
#define VIRT_PCIE_ECAM_SIZE 0x01000000ul    /* 16 MiB = 256 buses */

/* ------------------------------------------------ MMIO accessors
 * The MMU is off, so every data access is Device-nGnRnE: strongly ordered,
 * uncached. That makes DMA coherent "for free"; see docs for what changes
 * once real firmware turns caches on.
 */
static inline uint8_t  mmio_r8(uintptr_t a)  { return *(volatile uint8_t *)a; }
static inline uint16_t mmio_r16(uintptr_t a) { return *(volatile uint16_t *)a; }
static inline uint32_t mmio_r32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void mmio_w8(uintptr_t a, uint8_t v)   { *(volatile uint8_t *)a = v; }
static inline void mmio_w16(uintptr_t a, uint16_t v) { *(volatile uint16_t *)a = v; }
static inline void mmio_w32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void dsb(void) { __asm__ volatile("dsb sy" ::: "memory"); }

/* ------------------------------------------------ console (uart.c) */
void uart_init(void);
void uart_putc(char c);
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ------------------------------------------------ libc bits (lib.c) */
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
int memcmp(const void *a, const void *b, size_t n);
uint32_t crc32_sw(const void *p, size_t n);

/* ------------------------------------------------ timer (lib.c) */
uint64_t timer_now_us(void);
void udelay(uint64_t us);

/* ------------------------------------------------ interrupts (gic.c) */
typedef void (*irq_fn)(unsigned intid, void *arg);
void gic_init(void);
void gic_enable_spi(unsigned intid, irq_fn fn, void *arg);
void irq_enable(void);
bool gicv2m_msi(unsigned index, uint64_t *addr, uint32_t *data, unsigned *intid);

/* ------------------------------------------------ test bookkeeping */
extern int g_fails;
#define CHECK(cond, ...) do { int ok_ = !!(cond); g_fails += !ok_; \
	printf("[%s] ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); printf("\n"); } while (0)

#endif
