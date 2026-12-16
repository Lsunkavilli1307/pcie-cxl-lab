/*
 * app_main.c - retimer management application for the Nucleo-F091RC.
 * Built twice: once linked for slot A, once for slot B (APP_SLOT = 0/1).
 */
#include <string.h>
#include "rt.h"
#include "stm32f0.h"

void clock_init_48mhz(void);
void uart_init(uint32_t pclk);
void gpio_init(void);
void iwdg_start_2s(void);
void hal_watchdog_kick(void);

extern uint32_t _sram_vectors[48];      /* reserved at the start of RAM (linker) */
extern void (*const vector_table[48])(void);

/*
 * Cortex-M0 has no VTOR register, so an application that does not live at
 * address 0 cannot just "point" the CPU at its vector table. STM32F0 trick:
 * copy the table to the start of SRAM and remap SRAM to address 0x00000000.
 */
static void relocate_vectors(void)
{
	memcpy(_sram_vectors, (const void *)vector_table, sizeof(_sram_vectors));
	RCC_APB2ENR |= RCC_APB2ENR_SYSCFG;
	SYSCFG_CFGR1 = (SYSCFG_CFGR1 & ~3u) | SYSCFG_MEM_MODE_SRAM;
}

static void i2c_target_init(void)
{
	RCC_AHBENR |= RCC_AHBENR_IOPB;
	RCC_APB1ENR |= RCC_APB1ENR_I2C1;
	RCC_CFGR3 &= ~(1u << 4);                /* I2C1 clocked from HSI 8 MHz */
	/* PB8 SCL, PB9 SDA: AF1, open-drain, weak pull-up (the BeagleBone bus has 4.7k) */
	GPIO_MODER(GPIOB_BASE) = (GPIO_MODER(GPIOB_BASE) & ~(0xfu << 16)) | (0xau << 16);
	GPIO_OTYPER(GPIOB_BASE) |= 3u << 8;
	GPIO_PUPDR(GPIOB_BASE) = (GPIO_PUPDR(GPIOB_BASE) & ~(0xfu << 16)) | (0x5u << 16);
	GPIO_AFRH(GPIOB_BASE) = (GPIO_AFRH(GPIOB_BASE) & ~0xffu) | 0x11u;

	I2C_CR1(I2C1_BASE) = 0;
	I2C_TIMINGR(I2C1_BASE) = 0x10420F13u;   /* RM0091 table: 100 kHz @ 8 MHz */
	I2C_OAR1(I2C1_BASE) = I2C_OAR1_OA1EN | (RT_I2C_ADDR << 1);
	I2C_CR1(I2C1_BASE) = I2C_CR1_ADDRIE | I2C_CR1_RXIE | I2C_CR1_TXIE | I2C_CR1_STOPIE |
			     I2C_CR1_NACKIE | I2C_CR1_ERRIE | I2C_CR1_PE;
	nvic_set_prio(I2C1_IRQn, 0x80);         /* same priority as SysTick: never nest */
	NVIC_ISER = 1u << I2C1_IRQn;
}

/* The I2C target: hardware events -> core/i2c_proto.c */
void I2C1_IRQHandler(void)
{
	uint32_t isr = I2C_ISR(I2C1_BASE);

	if (isr & I2C_ISR_ADDR) {
		bool read = isr & I2C_ISR_DIR;
		if (read)
			I2C_ISR(I2C1_BASE) |= I2C_ISR_TXE;      /* flush a stale TX byte */
		i2c_proto_start(read);
		I2C_ICR(I2C1_BASE) = I2C_ICR_ADDRCF;      /* releases SCL */
	}
	if (isr & I2C_ISR_RXNE)
		i2c_proto_rx((uint8_t)I2C_RXDR(I2C1_BASE));
	if (isr & I2C_ISR_TXIS)
		I2C_TXDR(I2C1_BASE) = i2c_proto_tx();
	if (isr & I2C_ISR_NACKF)                        /* master NACKs the last byte it wants */
		I2C_ICR(I2C1_BASE) = I2C_ICR_NACKCF;
	if (isr & I2C_ISR_STOPF) {
		I2C_ICR(I2C1_BASE) = I2C_ICR_STOPCF;
		i2c_proto_stop();
	}
	if (isr & (I2C_ISR_BERR | I2C_ISR_ARLO | I2C_ISR_OVR))
		I2C_ICR(I2C1_BASE) = I2C_ICR_ERRS;
}

void SysTick_Handler(void)
{
	rt_tick_1ms();
}

int main(void)
{
	struct boot_rec b;

	relocate_vectors();
	clock_init_48mhz();
	uart_init(48000000);
	gpio_init();
	bootcfg_read(&b);
	rt_init(APP_SLOT, &b);

	i2c_target_init();
	SCB_SHPR3 = (SCB_SHPR3 & 0x00ffffffu) | (0x80u << 24);   /* SysTick priority */
	SYST_RVR = 48000 - 1;                                     /* 1 ms at 48 MHz */
	SYST_CVR = 0;
	SYST_CSR = 7;                                             /* core clock, IRQ, enable */
	iwdg_start_2s();

	for (;;) {
		rt_background();        /* flash work for firmware update */
		hal_watchdog_kick();    /* a hung main loop -> reset -> bootloader counts a failed trial */
		__asm__ volatile("wfi");
	}
}
