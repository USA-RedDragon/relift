ENTRY(_start)
SECTIONS { . = 0x03800000;  .text : { *(.text.start) *(.text*) } .rodata : { *(.rodata*) } .data : { *(.data*) } .bss : { *(.bss*) *(COMMON) } /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) } }
