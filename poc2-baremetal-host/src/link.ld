/* QEMU virt: RAM starts at 0x40000000. Leave room for the DTB QEMU puts there. */
ENTRY(_start)
SECTIONS
{
	. = 0x40080000;
	.text : { *(.text.boot) *(.text*) }
	.rodata : { *(.rodata*) }
	.data : { *(.data*) }
	. = ALIGN(16);
	__bss_start = .;
	.bss : { *(.bss*) *(COMMON) }
	. = ALIGN(16);
	__bss_end = .;
	. = ALIGN(4096);
	. += 0x10000;
	__stack_top = .;
	/* DMA-able memory for the device: ring, fence, buffers (identity mapped, no IOMMU) */
	. = ALIGN(0x100000);
	__dma_start = .;
	. += 0x400000;
	__dma_end = .;
}
