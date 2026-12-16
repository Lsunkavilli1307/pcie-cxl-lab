/*
 * startup.c - vector table and reset handler (shared by bootloader and app).
 * The linker script decides where it lands: 0x08000000 for the bootloader,
 * slot base + 0x100 (after the image header) for the application.
 */
#include <stdint.h>

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;
int main(void);

void Reset_Handler(void);
void Default_Handler(void);
void HardFault_Handler(void);
void SysTick_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void I2C1_IRQHandler(void)  __attribute__((weak, alias("Default_Handler")));

/* Cortex-M0: 16 system entries + 32 STM32F0 interrupts */
__attribute__((section(".isr_vector"), used))
void (*const vector_table[48])(void) = {
	(void (*)(void))&_estack,
	Reset_Handler,
	Default_Handler,            /* NMI */
	HardFault_Handler,
	0, 0, 0, 0, 0, 0, 0,
	Default_Handler,            /* SVCall */
	0, 0,
	Default_Handler,            /* PendSV */
	SysTick_Handler,
	[16 + 23] = I2C1_IRQHandler,
};

void Reset_Handler(void)
{
	uint32_t *src = &_sidata, *dst = &_sdata;

	while (dst < &_edata)           /* initialised data: flash -> RAM */
		*dst++ = *src++;
	for (dst = &_sbss; dst < &_ebss;)
		*dst++ = 0;
	main();
	for (;;)
		;
}

void Default_Handler(void)
{
	for (;;)
		;                       /* the watchdog will reset us */
}

void HardFault_Handler(void)
{
	for (;;)
		;
}
