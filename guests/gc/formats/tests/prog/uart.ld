/* A text and a data segment, each padded to 32 bytes as the IPL's DOL
 * loader expects, so elf2dol writes one text and one data section (with a
 * single writable and executable segment it would put the data in the
 * text section, where discovery cannot tell it from code). */
ENTRY(_start)
PHDRS
{
	text PT_LOAD FLAGS(5);
	data PT_LOAD FLAGS(6);
}
SECTIONS
{
	. = 0x80003100;
	.text : { *(.text.start) *(.text*) . = ALIGN(32); } :text
	.data : { *(.rodata*) *(.data*) *(.sdata*) *(.sdata2*) . = ALIGN(32); } :data
	.bss : { *(.sbss*) *(.bss*) *(COMMON) . = ALIGN(32); } :data
	/DISCARD/ : { *(.comment) *(.eh_frame*) }
}
