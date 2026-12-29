ENTRY(entry)
SECTIONS {
. = linked_base;
.text : { *(.text.entry) *(.text*) }
. = linked_base + 0x4000;
.rodata : { *(.rodata*) }
.data : { *(.data*) }
frequency = linked_base + 0x4208;
exit_result = linked_base + 0x4200;
/DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
