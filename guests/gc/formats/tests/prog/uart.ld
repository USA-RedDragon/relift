/* One text and one data section, each padded to 32 bytes as the IPL's
 * DOL loader expects. */
ENTRY(_start)
SECTIONS
{
	. = 0x80003100;
	.text : { *(.text.start) *(.text*) . = ALIGN(32); }
	.data : { *(.rodata*) *(.data*) *(.sdata*) *(.sdata2*) . = ALIGN(32); }
	.bss : { *(.sbss*) *(.bss*) *(COMMON) . = ALIGN(32); }
	/DISCARD/ : { *(.comment) *(.eh_frame*) }
}
