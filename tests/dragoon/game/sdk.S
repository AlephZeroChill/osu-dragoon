// The parts of the made-up sdk that are not C++.
    .macro function name
    .global \name
    .type \name, %function
\name:
    .cfi_startproc
    .endm
    .macro done name
    .cfi_endproc
    .size \name, . - \name
    .endm

    .text
// Those with a second result store it where the first argument said.
    .macro second name, number, size
function \name
    str x0, [sp, #-16]!
    .cfi_def_cfa_offset 16
    svc #\number
    ldr x9, [sp], #16
    .cfi_def_cfa_offset 0
    str \size, [x9]
    ret
done \name
    .endm
    .macro plain name, number
function \name
    svc #\number
    ret
done \name
    .endm

    second svc_set_heap_size, 0x1, x1
function svc_create_thread
    str x0, [sp, #-16]!
    .cfi_def_cfa_offset 16
    svc #0x8
    ldr x9, [sp], #16
    .cfi_def_cfa_offset 0
    str w1, [x9]
    ret
done svc_create_thread
    plain svc_start_thread, 0x9
    plain svc_exit_thread, 0xA
    plain svc_exit_process, 0x7
    plain svc_sleep, 0xB
    second svc_wait, 0x18, w1
    plain svc_lock, 0x1A
    plain svc_unlock, 0x1B
    plain svc_wait_key, 0x1C
    plain svc_signal_key, 0x1D
    plain svc_ticks, 0x1E
    plain svc_break, 0x26
    plain svc_print, 0x27

// Complete, although the runtime has its own: whoever runs them, the result must be the same.
function setjmp
    stp x19, x20, [x0]
    stp x21, x22, [x0, #16]
    stp x23, x24, [x0, #32]
    stp x25, x26, [x0, #48]
    stp x27, x28, [x0, #64]
    stp x29, x30, [x0, #80]
    mov x2, sp
    str x2, [x0, #96]
    stp d8, d9, [x0, #104]
    stp d10, d11, [x0, #120]
    stp d12, d13, [x0, #136]
    stp d14, d15, [x0, #152]
    mov w0, #0
    ret
done setjmp

function longjmp
    ldp x19, x20, [x0]
    ldp x21, x22, [x0, #16]
    ldp x23, x24, [x0, #32]
    ldp x25, x26, [x0, #48]
    ldp x27, x28, [x0, #64]
    ldp x29, x30, [x0, #80]
    ldr x2, [x0, #96]
    mov sp, x2
    ldp d8, d9, [x0, #104]
    ldp d10, d11, [x0, #120]
    ldp d12, d13, [x0, #136]
    ldp d14, d15, [x0, #152]
    cmp w1, #0
    cinc w0, w1, eq
    ret
done longjmp

// nn::os::detail::DispatchFiberContext, which the runtime replaces: pushes a frame, leaves the stack pointer in *x0,
// and takes the one in *x1.
function _ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_
    sub sp, sp, #0xF0
    stp x0, x19, [sp]
    stp x20, x21, [sp, #0x10]
    stp x22, x23, [sp, #0x20]
    stp x24, x25, [sp, #0x30]
    stp x26, x27, [sp, #0x40]
    stp x28, x29, [sp, #0x50]
    str x30, [sp, #0x60]
    stp q8, q9, [sp, #0x70]
    stp q10, q11, [sp, #0x90]
    stp q12, q13, [sp, #0xB0]
    stp q14, q15, [sp, #0xD0]
    mov x2, sp
    str x2, [x0]
    ldr x2, [x1]
    mov sp, x2
    ldp x0, x19, [sp]
    ldp x20, x21, [sp, #0x10]
    ldp x22, x23, [sp, #0x20]
    ldp x24, x25, [sp, #0x30]
    ldp x26, x27, [sp, #0x40]
    ldp x28, x29, [sp, #0x50]
    ldr x30, [sp, #0x60]
    ldp q8, q9, [sp, #0x70]
    ldp q10, q11, [sp, #0x90]
    ldp q12, q13, [sp, #0xB0]
    ldp q14, q15, [sp, #0xD0]
    add sp, sp, #0xF0
    ret
done _ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_

// nn::os::FinalizeFiber, where 13.0.5 has it: the runtime wraps the function at this address (hle_fiber.c).
    .section .fixed, "ax", %progbits
    .global finalize_fiber
    .type finalize_fiber, %function
finalize_fiber:
    .cfi_startproc
    stp x29, x30, [sp, #-16]!
    .cfi_def_cfa_offset 16
    .cfi_offset w30, -8
    .cfi_offset w29, -16
    mov x29, sp
    ldr x1, [x0, #0x58]
    add x1, x1, #1
    str x1, [x0, #0x58]
    cbnz x1, 1f
    mov w0, #55
    bl throw_int
1:  ldp x29, x30, [sp], #16
    ret
    .cfi_endproc
    .size finalize_fiber, . - finalize_fiber
