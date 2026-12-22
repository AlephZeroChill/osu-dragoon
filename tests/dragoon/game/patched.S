// Functions that others change: the runtime's code patches (made_up_game.py has them), and a mod's hooks and writes.
    .macro function name
    .text
    .balign 16
    .global \name
    .type \name, %function
\name:
    .cfi_startproc
    .endm
    .macro done name
    .cfi_endproc
    .size \name, . - \name
    .endm

function patched_one
    mov w0, #1          // becomes 2
    ret
done patched_one

function patched_more
    cmp w0, #8          // gets an `and w0, w0, #7` before it
    cset w1, lo
    add w0, w0, w1, lsl #8
    ret
done patched_more

function written
    mov w0, #5
    ret
done written

function inlined
    add w0, w0, #1
    cmp w0, #10
    .global inlined_at
inlined_at:
    add w0, w0, w0      // the hook changes w0 before this. The comparison must be kept
    cset w1, lo
    add w0, w0, w1, lsl #16
    ret
done inlined
