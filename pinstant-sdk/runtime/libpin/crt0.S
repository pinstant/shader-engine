// crt0.S - Pinstant game entry (ELF e_entry).
//
//   void _pin_start(const struct pin_boot *boot)       (x0)
//
// The kernel has loaded and relocated the image. We keep the kernel's
// sp/lr (so returning to the kernel is possible if the ABI cannot be
// obtained), switch to the game's own stack (__pin_stack_top_ptr -> end of a
// .bss array sized in pin_note.c), and call __pin_start_c(boot). If that ever
// returns, its value goes back to the kernel in w0 (= exit code).
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

    .section .text._pin_start, "ax"
    .global _pin_start
    .type _pin_start, %function
_pin_start:
    stp     x29, x30, [sp, #-32]!
    stp     x19, x20, [sp, #16]
    mov     x19, sp                     // kernel stack
    adrp    x9, __pin_stack_top_ptr
    ldr     x9, [x9, :lo12:__pin_stack_top_ptr]
    and     x9, x9, #~15
    mov     sp, x9
    mov     x29, #0                     // end of frame chain for debuggers
    bl      __pin_start_c
    mov     sp, x19
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
    .size _pin_start, . - _pin_start
