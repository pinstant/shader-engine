// pin_note.c - the game's ".note.pinstant" ELF note (ABI major it needs,
// table size, SDK version) and its stack. `pin build` compiles this file
// for each game with -DPIN_STACK_SIZE=<bytes> (pin.json "stack_size");
// libpin.a holds a default copy (1 MB stack) for other build systems.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdint.h>
#include <pinstant/pin_abi.h>
#include <pinstant/pin_version.h>

/* The table size the program needs: the whole table of this header, or
 * minor PIN_ABI_MIN_MINOR's (pin.json build.abi_min_minor). libpin's crt
 * asks the kernel for this size, so the two always agree. */
#ifdef PIN_ABI_MIN_MINOR
#define PIN_NOTE_MIN_SIZE PIN_ABI_SIZE_FOR(PIN_ABI_MAJOR, PIN_ABI_MIN_MINOR)
#else
#define PIN_NOTE_MIN_SIZE sizeof(struct pin_abi)
#endif

#ifndef PIN_STACK_SIZE
#define PIN_STACK_SIZE (1024 * 1024)
#endif

struct pin_note {
    uint32_t namesz, descsz, type;
    char name[12];                    // "Pinstant\0" padded to 4
    struct pin_elf_note_desc desc;
};

__attribute__((section(".note.pinstant"), used, aligned(4)))
const struct pin_note __pin_note = {
    9, sizeof(struct pin_elf_note_desc), PIN_NOTE_TYPE_ABI,
    "Pinstant",
    { PIN_ABI_MAJOR, PIN_NOTE_MIN_SIZE, PIN_STACK_SIZE, 0, PIN_SDK_VERSION },
};

__attribute__((section(".bss.pin_stack"), aligned(16)))
static uint8_t pin_stack[PIN_STACK_SIZE];
// crt0 loads this (a RELATIVE-relocated pointer) and switches to it
uint8_t *const __pin_stack_top_ptr = pin_stack + PIN_STACK_SIZE;
