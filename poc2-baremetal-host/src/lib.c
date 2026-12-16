/* lib.c - the little libc and console a bare-metal program needs */
#include <stdarg.h>
#include "bm.h"

int g_fails;

/* ------------------------------------------------------------ PL011 UART */
#define UART_DR     0x000
#define UART_FR     0x018
#define UART_FR_TXFF (1u << 5)

void uart_init(void) { /* QEMU's PL011 works without configuration */ }

void uart_putc(char c)
{
	if (c == '\n')
		uart_putc('\r');
	while (mmio_r32(VIRT_UART0_BASE + UART_FR) & UART_FR_TXFF)
		;
	mmio_w32(VIRT_UART0_BASE + UART_DR, (uint8_t)c);
}

/* ------------------------------------------------------------ printf
 * Supports %c %s %d %u %x %lx %llx %lu %ld %p with optional '0' and width. */
static void put_num(unsigned long long v, int base, int width, char pad, bool neg)
{
	char buf[24];
	int i = 0;

	do {
		unsigned d = v % base;
		buf[i++] = d < 10 ? '0' + d : 'a' + d - 10;
		v /= base;
	} while (v);
	if (neg)
		buf[i++] = '-';
	while (i < width)
		buf[i++] = pad;
	while (i)
		uart_putc(buf[--i]);
}

int printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	for (; *fmt; fmt++) {
		if (*fmt != '%') {
			uart_putc(*fmt);
			continue;
		}
		fmt++;
		char pad = ' ';
		int width = 0, lng = 0;
		if (*fmt == '0')
			pad = '0', fmt++;
		while (*fmt >= '0' && *fmt <= '9')
			width = width * 10 + (*fmt++ - '0');
		while (*fmt == 'l')
			lng++, fmt++;
		switch (*fmt) {
		case 'c': uart_putc((char)va_arg(ap, int)); break;
		case 's': {
			const char *s = va_arg(ap, const char *);
			int n = 0;
			while (s[n])
				n++;
			for (; n < width; width--)
				uart_putc(' ');
			while (*s)
				uart_putc(*s++);
			break;
		}
		case 'd': {
			long long v = lng ? va_arg(ap, long long) : va_arg(ap, int);
			put_num(v < 0 ? -v : v, 10, width, pad, v < 0);
			break;
		}
		case 'u':
			put_num(lng ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned), 10, width, pad, false);
			break;
		case 'x':
			put_num(lng ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned), 16, width, pad, false);
			break;
		case 'p':
			uart_putc('0'); uart_putc('x');
			put_num((uintptr_t)va_arg(ap, void *), 16, 0, '0', false);
			break;
		case '%': uart_putc('%'); break;
		default: uart_putc('?'); break;
		}
	}
	va_end(ap);
	return 0;
}

/* ------------------------------------------------------------ mem*
 * Byte loops on purpose: with the MMU off, unaligned accesses fault,
 * so we must never let the compiler's "clever" versions run here. */
void *memset(void *d, int c, size_t n)
{
	volatile uint8_t *p = d;
	while (n--)
		*p++ = (uint8_t)c;
	return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
	volatile uint8_t *dp = d;
	const volatile uint8_t *sp = s;
	while (n--)
		*dp++ = *sp++;
	return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	for (; n; n--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

uint32_t crc32_sw(const void *p, size_t n)
{
	const uint8_t *b = p;
	uint32_t c = 0xffffffffu;

	while (n--) {
		c ^= *b++;
		for (int k = 0; k < 8; k++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
	}
	return c ^ 0xffffffffu;
}

/* ------------------------------------------------------------ generic timer */
uint64_t timer_now_us(void)
{
	uint64_t cnt, frq;

	__asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(cnt));
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
	return cnt / (frq / 1000000);
}

void udelay(uint64_t us)
{
	uint64_t end = timer_now_us() + us;
	while (timer_now_us() < end)
		;
}
