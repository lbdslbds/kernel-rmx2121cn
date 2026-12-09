/* SPDX-License-Identifier: MIT */
/*
 * Diagnostic AArch64 Image entry for the measured RMX2121 boot address.
 * The prefix relocates the ordinary ACK Image downward without using a stack.
 * LK's address is checked at runtime. Boot registers x0-x3 are preserved.
 */
	.section .text, "ax", %progbits
	.p2align  2
	.global _start
_start:
	b	relocate
	.long	0
	.quad	0x80000			/* Legacy load offset from a 2 MiB boundary */
	.quad	wrapped_memory_size	/* Prefix plus effective ACK Image size */
	.quad	0xa			/* LE, 4 KiB, position independent protocol */
	.quad	0
	.quad	0
	.quad	0
	.long	0x644d5241
	.long	0

relocate:
	adr	x4, _start
	ldr	x5, =0x40080000
	cmp	x4, x5
	b.ne	stop
	/* Match the exact FDT handoff measured with the instrumented 4.14. */
	ldr	x6, =0x4bc80000
#ifndef RMX_QEMU_RELOCATION_TEST
	cmp	x0, x6
	b.ne	stop
#else
	tst	x0, #7
	b.ne	stop
#endif
	ldr	w7, [x0]
	rev	w7, w7
	ldr	w8, =0xd00dfeed
	cmp	w7, w8
	b.ne	stop
	ldr	w7, [x0, #4]
	rev	w7, w7
	cmp	w7, #40
	b.lo	stop
	cmp	w7, #0x200, lsl #12
	b.hi	stop
	mrs	x7, CurrentEL
	cmp	x7, #8
	b.eq	1f
	cmp	x7, #4
	b.ne	stop
	mrs	x7, sctlr_el1
	b	2f
1:
	mrs	x7, sctlr_el2
2:
	tst	x7, #1			/* Boot protocol requires MMU off */
	b.ne	stop
	/* Run copy loop above the source; the destination overlaps its prefix. */
	b	copy_stage

stop:
	wfe
	b	stop
	.ltorg

	.section .text.copy, "ax", %progbits
	.p2align  2
copy_stage:
	adrp	x4, payload_start
	add	x4, x4, :lo12:payload_start
	adrp	x5, payload_end
	add	x5, x5, :lo12:payload_end
	ldr	x6, =0x40000000
	mov	x7, x6
3:
	ldr	x8, [x4], #8
	str	x8, [x6], #8
	cmp	x4, x5
	b.lo	3b
	/* Clean the copied bytes to PoC, then discard stale instructions. */
	mrs	x9, ctr_el0
	ubfx	x9, x9, #16, #4
	mov	x10, #4
	lsl	x10, x10, x9
	mov	x11, x7
4:
	dc	cvac, x11
	add	x11, x11, x10
	cmp	x11, x6
	b.lo	4b
	dsb	sy
	ic	iallu
	dsb	sy
	isb
	br	x7
	.ltorg
