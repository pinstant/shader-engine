/*
 * pinstant.ld - link a Pinstant game as an AArch64 static PIE (ET_DYN at 0).
 *
 *   ld.lld -pie --no-dynamic-linker -z max-page-size=4096 -T pinstant.ld \
 *          --gc-sections -e _pin_start <objects> libpin.a libpgl.a libc.a libm.a
 *
 * The kernel loads the PT_LOAD segments at a 2 MB aligned base, applies the
 * R_AARCH64_RELATIVE relocations listed by PT_DYNAMIC (DT_RELA/DT_RELASZ)
 * and jumps to _pin_start. Nothing else is supported: no TLS, no PLT, no
 * other relocation types (pin build checks this).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
OUTPUT_FORMAT("elf64-littleaarch64")
OUTPUT_ARCH(aarch64)
ENTRY(_pin_start)

PHDRS
{
    text    PT_LOAD FLAGS(5);           /* R X */
    rodata  PT_LOAD FLAGS(4);           /* R   */
    data    PT_LOAD FLAGS(6);           /* R W */
    dynamic PT_DYNAMIC FLAGS(6);
    note    PT_NOTE FLAGS(4);
}

SECTIONS
{
    . = 0;
    __pin_image_start = .;

    .text : {
        KEEP(*(.text._pin_start))
        *(.text .text.*)
    } :text

    . = ALIGN(4096);
    .note.pinstant : { KEEP(*(.note.pinstant)) } :rodata :note
    .rodata : { *(.rodata .rodata.*) } :rodata
    .dynsym  : { *(.dynsym) } :rodata
    .dynstr  : { *(.dynstr) } :rodata
    .hash    : { *(.hash) } :rodata
    .gnu.hash : { *(.gnu.hash) } :rodata
    .rela.dyn : {
        __rela_start = .;
        *(.rela.dyn .rela.*)
        __rela_end = .;
    } :rodata

    . = ALIGN(4096);
    .init_array : {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } :data
    .fini_array : {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } :data
    .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) } :data
    .dynamic : { *(.dynamic) } :data :dynamic
    .got : { *(.got .got.*) } :data
    .data : { *(.data .data.*) } :data
    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } :data

    . = ALIGN(4096);
    __pin_image_end = .;

    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.note.gnu.*) *(.eh_frame*) *(.interp) }
}
