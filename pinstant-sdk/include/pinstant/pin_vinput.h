/*
 * pin_vinput.h - virtual input devices: create a keyboard, mouse or gamepad
 * and push events into it. The console treats it like a USB device (events,
 * held keys, Home / Guide, button hints, the screensaver). Header-only.
 *
 * For streaming servers, remote-play, a Bluetooth input service,
 * accessibility and macro apps. Needs the manifest permission
 * "input.inject", which the store grants only to approved apps (games never
 * get it). The player sees a "Remote input" indicator and can revoke it from
 * the mini-dash at any time. Everything held is released when your program
 * exits, crashes or is suspended.
 *
 * These are ABI entries at the proposal stage (Pi400ConsoleProject
 * docs/virtual-input.md). Until pin_abi.h has them, this header calls them by
 * their table position; on a kernel without them every call returns
 * PIN_E_NOSYS.
 *
 *   struct pin_vdev_desc d = { sizeof d, PIN_VDEV_PAD, PIN_PAD_KIND_PS5, 0, "Player 1 (stream)" };
 *   int pad = pin_vinput_create(&d);
 *   struct pin_vev ev[2] = { { PIN_VEV_PAD_BUTTON, PIN_PAD_A, 1, 0 },
 *                            { PIN_VEV_PAD_AXIS, PIN_PAD_AXIS_LX, -20000, 0 } };
 *   pin_vinput_push(pad, ev, 2);
 *   ...
 *   pin_vinput_release(pad);     // client dropped: nothing stays held
 *   pin_vinput_destroy(pad);
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_VINPUT_H
#define PINSTANT_PIN_VINPUT_H

#include <stdint.h>
#include <stddef.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PIN_VDEV_KEYBOARD
#define PIN_VDEV_KEYBOARD 1
#define PIN_VDEV_MOUSE    2
#define PIN_VDEV_PAD      3
struct pin_vdev_desc {
    uint32_t size;          /* sizeof(struct pin_vdev_desc) */
    uint32_t type;          /* PIN_VDEV_* */
    uint32_t pad_kind;      /* pads: PIN_PAD_KIND_* (button hints follow it); 0 = Xbox One */
    int32_t  player;        /* pads: slot 0..3 wanted, -1 = first free */
    const char *name;       /* shown in the indicator, up to 31 bytes */
};
#define PIN_VEV_KEY          1   /* code = HID usage (modifiers 0xE0..0xE7 too), value = 1 down / 0 up */
#define PIN_VEV_MOUSE_MOVE   2   /* value = dx, value2 = dy */
#define PIN_VEV_MOUSE_BUTTON 3   /* code = 0 left, 1 right, 2 middle; value = down */
#define PIN_VEV_MOUSE_WHEEL  4   /* value = vertical clicks, value2 = horizontal */
#define PIN_VEV_PAD_BUTTON   5   /* code = PIN_PAD_* (GUIDE works as Home), value = down */
#define PIN_VEV_PAD_AXIS     6   /* code = PIN_PAD_AXIS_*: sticks -32768..32767, triggers 0..32767 */
struct pin_vev { uint16_t type, code; int32_t value, value2; };
#endif
#ifndef PIN_EV_MOUSE_WHEEL
#define PIN_EV_MOUSE_WHEEL 7     /* what apps receive from a mouse wheel */
#endif
#ifndef PIN_DEV_SOURCE_USB
#define PIN_DEV_SOURCE_USB       0   /* PIN_EV_DEVICE_ADDED value: where a device comes from */
#define PIN_DEV_SOURCE_VIRTUAL   1
#define PIN_DEV_SOURCE_BLUETOOTH 2
#endif
#ifndef PIN_PERM_INPUT_INJECT
#define PIN_PERM_INPUT_INJECT (1ull << 5)
#endif

/* Table positions (after the rc8 microapp entries 98..103). */
#define PIN_VINPUT_IX_CREATE  104
#define PIN_VINPUT_IX_PUSH    105
#define PIN_VINPUT_IX_RELEASE 106
#define PIN_VINPUT_IX_DESTROY 107

static inline void *pin_vinput_entry_(unsigned ix)
{
    const struct pin_abi *a = __pin_abi;
    if (!a || a->size < 16u + 8u * (ix + 1u)) return 0;
    return ((void *const *)(const void *)((const char *)a + 16))[ix];
}

/* A handle > 0, or PIN_E_ACCES (no permission, or revoked by the player),
 * PIN_E_BUSY (limits: 4 per program, 8 in all; the pad slot is taken),
 * PIN_E_INVAL. */
static inline int pin_vinput_create(const struct pin_vdev_desc *d)
{
    int (*f)(const struct pin_vdev_desc *) = (int (*)(const struct pin_vdev_desc *))pin_vinput_entry_(PIN_VINPUT_IX_CREATE);
    return f ? f(d) : PIN_E_NOSYS;
}

/* Apply n events in order, together (a pad's buttons and sticks at once).
 * Returns how many were applied: at most 1000 a second per device after a
 * burst of 256; the rest are dropped. */
static inline int pin_vinput_push(int h, const struct pin_vev *ev, uint32_t n)
{
    int (*f)(int, const struct pin_vev *, uint32_t) =
        (int (*)(int, const struct pin_vev *, uint32_t))pin_vinput_entry_(PIN_VINPUT_IX_PUSH);
    return f ? f(h, ev, n) : PIN_E_NOSYS;
}

/* Let go of everything the device holds (keys, buttons, sticks centred). */
static inline int pin_vinput_release(int h)
{
    int (*f)(int) = (int (*)(int))pin_vinput_entry_(PIN_VINPUT_IX_RELEASE);
    return f ? f(h) : PIN_E_NOSYS;
}

/* Release, then remove the device (pads: PIN_EV_DEVICE_REMOVED). */
static inline int pin_vinput_destroy(int h)
{
    int (*f)(int) = (int (*)(int))pin_vinput_entry_(PIN_VINPUT_IX_DESTROY);
    return f ? f(h) : PIN_E_NOSYS;
}

/* Conveniences */
static inline int pin_vinput_key(int h, uint16_t usage, int down)
{
    struct pin_vev e = { PIN_VEV_KEY, usage, down ? 1 : 0, 0 };
    return pin_vinput_push(h, &e, 1);
}

static inline int pin_vinput_mouse_move(int h, int dx, int dy)
{
    struct pin_vev e = { PIN_VEV_MOUSE_MOVE, 0, dx, dy };
    return pin_vinput_push(h, &e, 1);
}

#ifdef __cplusplus
}
#endif
#endif
