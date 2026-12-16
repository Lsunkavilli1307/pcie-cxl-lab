/*
 * hal_stm32.c - HAL for the Nucleo-F091RC, shared by bootloader and application.
 *
 * Pins (Nucleo-64 / Arduino header):
 *   PA2/PA3  USART2 TX/RX  -> ST-LINK virtual COM port, 115200 8N1 (debug log)
 *   PB8/PB9  I2C1 SCL/SDA  -> Arduino D15/D14 -> BeagleBone P9_19/P9_20 (I2C2)
 *   PA8      ALERT#        -> Arduino D7, open-drain, active low -> BeagleBone GPIO
 *   PA5      LD2 (green)   -> on while the link is up
 */
#include "rt.h"
#include "stm32f0.h"

/* ------------------------------------------------------------- clocks */
void clock_init_48mhz(void)
{
	/* 48 MHz needs one flash wait state: set it BEFORE raising the clock */
	FLASH_ACR = FLASH_ACR_LATENCY1 | FLASH_ACR_PRFTBE;
	RCC_CR2 |= RCC_CR2_HSI48ON;
	while (!(RCC_CR2 & RCC_CR2_HSI48RDY))
		;
	RCC_CFGR = (RCC_CFGR & ~3u) | RCC_CFGR_SW_HSI48;
	while ((RCC_CFGR & RCC_CFGR_SWS_MASK) != (RCC_CFGR_SW_HSI48 << 2))
		;
}

/* ------------------------------------------------------------- console */
void uart_init(uint32_t pclk)
{
	RCC_AHBENR |= RCC_AHBENR_IOPA;
	RCC_APB1ENR |= RCC_APB1ENR_USART2;
	/* PA2, PA3: alternate function 1 */
	GPIO_MODER(GPIOA_BASE) = (GPIO_MODER(GPIOA_BASE) & ~(0xfu << 4)) | (0xau << 4);
	GPIO_AFRL(GPIOA_BASE) = (GPIO_AFRL(GPIOA_BASE) & ~(0xffu << 8)) | (0x11u << 8);
	USART_BRR(USART2_BASE) = (pclk + 57600) / 115200;
	USART_CR1(USART2_BASE) = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

void hal_puts(const char *s)
{
	for (; *s; s++) {
		while (!(USART_ISR(USART2_BASE) & USART_ISR_TXE))
			;
		USART_TDR(USART2_BASE) = (uint8_t)*s;
	}
}

/* ------------------------------------------------------------- critical sections */
uint32_t hal_irq_save(void)
{
	uint32_t primask;
	__asm__ volatile("mrs %0, primask\n cpsid i" : "=r"(primask) :: "memory");
	return primask;
}

void hal_irq_restore(uint32_t primask)
{
	__asm__ volatile("msr primask, %0" :: "r"(primask) : "memory");
}

void hal_reboot(void)
{
	hal_puts("rt: reboot\r\n");
	while (!(USART_ISR(USART2_BASE) & USART_ISR_TC))
		;
	__asm__ volatile("dsb");
	SCB_AIRCR = 0x05FA0004u;        /* VECTKEY | SYSRESETREQ */
	for (;;)
		;
}

/* ------------------------------------------------------------- watchdog */
void iwdg_start_2s(void)
{
	IWDG_KR = 0xCCCC;               /* start (also starts the LSI oscillator) */
	IWDG_KR = 0x5555;               /* unlock PR/RLR */
	IWDG_PR = 4;                    /* LSI/64 -> ~625 Hz */
	IWDG_RLR = 1250;                /* ~2 s */
	while (IWDG_SR)
		;
	IWDG_KR = 0xAAAA;
}

void hal_watchdog_kick(void)
{
	IWDG_KR = 0xAAAA;               /* harmless if the watchdog was never started */
}

/* ------------------------------------------------------------- flash
 * Single-bank flash: while a page erases (~20-40 ms) the CPU stalls on
 * instruction fetch, so interrupts are delayed too. The I2C target keeps
 * SCL stretched meanwhile; the BMC simply sees a slow transaction.
 */
static void flash_unlock(void)
{
	if (FLASH_CR & FLASH_CR_LOCK) {
		FLASH_KEYR = FLASH_KEY1;
		FLASH_KEYR = FLASH_KEY2;
	}
}

static int flash_wait(void)
{
	while (FLASH_SR & FLASH_SR_BSY)
		;
	uint32_t sr = FLASH_SR;
	FLASH_SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;   /* write-1-to-clear */
	return (sr & (FLASH_SR_PGERR | FLASH_SR_WRPRTERR)) ? -1 : 0;
}

int hal_flash_erase(uint32_t addr, uint32_t len)
{
	int r = 0;

	if ((addr | len) % FLASH_PAGE_SIZE || addr < SLOT_A_ADDR)   /* never erase the bootloader */
		return -1;
	flash_unlock();
	for (uint32_t a = addr; a < addr + len && !r; a += FLASH_PAGE_SIZE) {
		hal_watchdog_kick();        /* 56 pages can take > 2 s in total */
		FLASH_CR |= FLASH_CR_PER;
		FLASH_AR = a;
		FLASH_CR |= FLASH_CR_STRT;
		r = flash_wait();
		FLASH_CR &= ~FLASH_CR_PER;
	}
	FLASH_CR |= FLASH_CR_LOCK;
	return r;
}

int hal_flash_write(uint32_t addr, const void *src, uint32_t len)
{
	const uint8_t *s = src;
	int r = 0;

	if ((addr | len) & 1 || addr < SLOT_A_ADDR)
		return -1;
	flash_unlock();
	FLASH_CR |= FLASH_CR_PG;
	for (uint32_t i = 0; i < len && !r; i += 2) {
		REG16(addr + i) = (uint16_t)(s[i] | s[i + 1] << 8);   /* half-word programming only */
		r = flash_wait();
		if (!r && REG16(addr + i) != (uint16_t)(s[i] | s[i + 1] << 8))
			r = -1;                                             /* read-back verify */
	}
	FLASH_CR &= ~FLASH_CR_PG;
	FLASH_CR |= FLASH_CR_LOCK;
	return r;
}

const uint8_t *hal_flash_ptr(uint32_t addr)
{
	return (const uint8_t *)addr;   /* flash is memory mapped */
}

/* ------------------------------------------------------------- GPIO: LED + ALERT# */
void gpio_init(void)
{
	RCC_AHBENR |= RCC_AHBENR_IOPA | RCC_AHBENR_IOPB;
	/* PA5 LED: output push-pull */
	GPIO_MODER(GPIOA_BASE) = (GPIO_MODER(GPIOA_BASE) & ~(3u << 10)) | (1u << 10);
	/* PA8 ALERT#: output open-drain, released (high) */
	GPIO_BSRR(GPIOA_BASE) = 1u << 8;
	GPIO_OTYPER(GPIOA_BASE) |= 1u << 8;
	GPIO_MODER(GPIOA_BASE) = (GPIO_MODER(GPIOA_BASE) & ~(3u << 16)) | (1u << 16);
}

void hal_link_led(bool on)
{
	GPIO_BSRR(GPIOA_BASE) = on ? 1u << 5 : 1u << (5 + 16);
}

void hal_alert_pin(bool asserted)
{
	/* active low: asserted pulls the line to ground */
	GPIO_BSRR(GPIOA_BASE) = asserted ? 1u << (8 + 16) : 1u << 8;
}
