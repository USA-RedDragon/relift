SECTIONS
{
    . = 0;
    .text : ALIGN(0x4000) {
        __text_start = .;
        QUAD(0) QUAD(0) QUAD(0) QUAD(0)
        *(.text .text.*)
    }
    .rodata : ALIGN(0x10) { *(.rodata .rodata.*) }
    .eh_frame : {
        __eh_frame_start = .;
        KEEP(*(.eh_frame))
        __eh_frame_end = .;
    }
    .eh_frame_hdr : {
        __eh_frame_hdr_start = .;
        KEEP(*(.eh_frame_hdr))
        __eh_frame_hdr_end = .;
    }
    .data.rel.ro : ALIGN(0x4000) { *(.data.rel.ro .data.rel.ro.*) }
    .init_array : {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) .init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    }
    .fini_array : {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) .fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    }
    .dynamic : { *(.dynamic) }
    .tls : {
        *(.tdata .tdata.*)
        *(.tbss .tbss.*)
    }
    .got : { *(.got) }
    .got.plt : { *(.got.plt) }
    .data.sce_process_param : ALIGN(0x4000) { KEEP(*(.data.sce_process_param)) }
    .data.sce_module_param : ALIGN(0x4000) { KEEP(*(.data.sce_module_param)) }
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
}
