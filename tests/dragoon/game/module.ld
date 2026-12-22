/* A module as the console lays it out: code from 0 on, then read-only data, then data. */
PHDRS { text PT_LOAD FLAGS(5); ro PT_LOAD FLAGS(4); data PT_LOAD FLAGS(6); dynamic PT_DYNAMIC FLAGS(6); }
SECTIONS {
    . = 0;
    .text : {
        LONG(0) LONG(mod0 - 0)
        . = 0x80;   /* (an NRO's header) */
        *(.text .text.*)
        . = DEFINED(fixed_at) ? fixed_at : .;
        *(.fixed)
    } :text
    .plt : { *(.plt) } :text
    . = ALIGN(0x1000);
    .rodata : {
        LONG(0) LONG(4) BYTE(0x74) BYTE(0x65) BYTE(0x73) BYTE(0x74) LONG(0)
        . = ALIGN(8);
        mod0 = .;
        LONG(0x30444F4D) LONG(_DYNAMIC - mod0) LONG(bss_start - mod0) LONG(bss_end - mod0)
        LONG(eh_start - mod0) LONG(eh_end - mod0) LONG(0)
        *(.rodata .rodata.*)
    } :ro
    .hash : { *(.hash) }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .rela.dyn : { *(.rela.dyn) }
    .rela.plt : { *(.rela.plt) }
    .gcc_except_table : { *(.gcc_except_table .gcc_except_table.*) }
    .eh_frame_hdr : { eh_start = .; *(.eh_frame_hdr) eh_end = .; }
    .eh_frame : { *(.eh_frame) }
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) } :data
    . = ALIGN(8);
    .init_array : { PROVIDE_HIDDEN(init_start = .); *(SORT_BY_INIT_PRIORITY(.init_array.*)) *(.init_array) PROVIDE_HIDDEN(init_end = .); }
    .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) *(.entry) }
    .dynamic : { *(.dynamic) } :data :dynamic
    .got : { *(.got) *(.got.plt) } :data
    . = ALIGN(16);
    bss_start = .;
    .bss : { *(.bss .bss.*) *(COMMON) } :data
    . = ALIGN(16);
    bss_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.gnu.hash) *(.interp) }
}
