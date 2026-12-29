ENTRY(entry)
SECTIONS {
. = linked_base;
.text : { *(.text.entry) *(.text*) }
. = linked_base + 0x4000;
.rodata : { *(.rodata*) }
.data : { *(.data*) }
exit_result = linked_base + 0x4200;
/DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}