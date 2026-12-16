/*
 * start.S - AArch64 bare-metal entry for QEMU "virt".
 * QEMU loads the ELF and jumps to _start at EL1 with the MMU and caches off.
 */
	.section .text.boot, "ax"
	.global _start
_start:
	mrs	x0, mpidr_el1		/* park every CPU except CPU0 */
	and	x0, x0, #0xff
	cbnz	x0, park

	ldr	x0, =__stack_top
	mov	sp, x0

	ldr	x0, =__bss_start	/* C expects zeroed .bss */
	ldr	x1, =__bss_end
1:	cmp	x0, x1
	b.hs	2f
	str	xzr, [x0], #8
	b	1b
2:
	ldr	x0, =vectors		/* exception vector table */
	msr	vbar_el1, x0
	isb

	bl	main
	bl	semihost_exit		/* main's return value -> QEMU exit code */
park:
	wfe
	b	park

/* ---------------------------------------------------------------------
 * Exception vectors: 16 entries x 0x80 bytes. We only expect IRQs taken
 * from EL1 using SP_EL1 (offset 0x280); anything else is reported as a crash.
 */
	.macro	SAVE_REGS
	sub	sp, sp, #(22 * 8)
	stp	x0, x1, [sp, #0]
	stp	x2, x3, [sp, #16]
	stp	x4, x5, [sp, #32]
	stp	x6, x7, [sp, #48]
	stp	x8, x9, [sp, #64]
	stp	x10, x11, [sp, #80]
	stp	x12, x13, [sp, #96]
	stp	x14, x15, [sp, #112]
	stp	x16, x17, [sp, #128]
	stp	x18, x29, [sp, #144]
	mrs	x0, elr_el1
	mrs	x1, spsr_el1
	stp	x30, x0, [sp, #160]
	str	x1, [sp, #176]
	.endm

	.macro	RESTORE_REGS
	ldr	x1, [sp, #176]
	ldp	x30, x0, [sp, #160]
	msr	spsr_el1, x1
	msr	elr_el1, x0
	ldp	x0, x1, [sp, #0]
	ldp	x2, x3, [sp, #16]
	ldp	x4, x5, [sp, #32]
	ldp	x6, x7, [sp, #48]
	ldp	x8, x9, [sp, #64]
	ldp	x10, x11, [sp, #80]
	ldp	x12, x13, [sp, #96]
	ldp	x14, x15, [sp, #112]
	ldp	x16, x17, [sp, #128]
	ldp	x18, x29, [sp, #144]
	add	sp, sp, #(22 * 8)
	.endm

	.macro	VENTRY kind
	.balign	0x80
	SAVE_REGS
	mov	x0, #\kind
	b	vec_common
	.endm

	.balign	0x800
vectors:
	VENTRY	0	/* cur EL, SP0: sync */
	VENTRY	1	/*              irq  */
	VENTRY	2	/*              fiq  */
	VENTRY	3	/*              serr */
	VENTRY	4	/* cur EL, SPx: sync */
	VENTRY	5	/*              irq  <- the one we use */
	VENTRY	6	/*              fiq  */
	VENTRY	7	/*              serr */
	VENTRY	8	/* lower EL A64 ... */
	VENTRY	9
	VENTRY	10
	VENTRY	11
	VENTRY	12
	VENTRY	13
	VENTRY	14
	VENTRY	15

vec_common:
	mrs	x1, esr_el1
	mrs	x2, elr_el1
	mrs	x3, far_el1
	bl	exception_handler	/* returns only for IRQs */
	RESTORE_REGS
	eret

/* QEMU semihosting SYS_EXIT_EXTENDED: exit QEMU with status in w0 */
	.global	semihost_exit
semihost_exit:
	ldr	x2, =semihost_block
	mov	x3, #0x26
	movk	x3, #2, lsl #16		/* ADP_Stopped_ApplicationExit = 0x20026 */
	str	x3, [x2]
	sxtw	x0, w0
	str	x0, [x2, #8]
	mov	x1, x2
	mov	w0, #0x20		/* SYS_EXIT_EXTENDED */
	hlt	#0xf000
	b	park

	.section .bss
	.balign	8
semihost_block:
	.space	16
