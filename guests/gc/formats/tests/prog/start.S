/* Entry: a stack below 0x81700000 and a call to main_. The IPL (and
 * relift's HLE boot, and Dolphin's) leave translation on with the BATs
 * mapping 0x80000000 and 0xC0000000 onto MEM1 and the device registers. */
	.section .text.start, "ax"
	.globl _start
_start:
	lis 1, 0x816f
	ori 1, 1, 0xfff0
	li 0, 0
	stwu 0, -16(1)
	bl main_
1:	b 1b
