// The NRO's file, for the game to load: the build gives its path.
    .section .rodata.nro, "a", %progbits
    .balign 4096
    .global nro_start
nro_start:
    .incbin NRO
    .global nro_end
nro_end:
    .hword 0
