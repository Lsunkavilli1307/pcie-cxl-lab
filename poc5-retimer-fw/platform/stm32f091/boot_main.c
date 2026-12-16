/*
 * boot_main.c - first-stage bootloader (16 KiB at 0x08000000).
 *
 * 1. decide which slot to boot (core/boot.c: trial counting, rollback)
 * 2. check the image (header CRC, payload CRC, load address)
 * 3. jump: load the app's stack pointer and reset vector from its table
 *
 * The bootloader itself is never updated in the field, so it is small and
 * has no I2C stack: if no image is valid it blinks the LED forever.
 */
#include "rt.h"
#include "stm32f0.h"

void uart_init(uint32_t pclk);
void gpio_init(void);

static void jump_to(uint32_t vectors)
{
	uint32_t sp = ((const uint32_t *)vectors)[0];
	uint32_t pc = ((const uint32_t *)vectors)[1];

	__asm__ volatile(
		"msr msp, %0\n"
		"bx %1\n" :: "r"(sp), "r"(pc));
	for (;;)
		;
}

int main(void)
{
	struct boot_rec b;

	uart_init(8000000);             /* bootloader stays on the 8 MHz HSI */
	gpio_init();
	hal_puts("\r\nRT-4 bootloader\r\n");
	int slot = boot_select(&b);
	if (slot < 0) {
		hal_puts("boot: no valid image\r\n");
		for (;;) {
			hal_link_led(true);
			for (volatile int i = 0; i < 200000; i++)
				;
			hal_link_led(false);
			for (volatile int i = 0; i < 200000; i++)
				;
		}
	}
	rt_printf("boot: slot %c%s trial %u, boot #%u\r\n", 'A' + slot,
		  b.pending == slot ? " (pending)" : "", b.trial, b.boot_count);
	while (!(USART_ISR(USART2_BASE) & USART_ISR_TC))
		;
	jump_to(slot_addr(slot) + IMG_HDR_SIZE);
	return 0;
}
