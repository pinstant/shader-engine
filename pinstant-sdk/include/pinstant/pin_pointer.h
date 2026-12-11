/*
 * pin_pointer.h - the OS mouse pointer: opt in, and the console draws a glass
 * pointer on its own display plane (no drawing, no frame time for you). It
 * follows the mouse in 1920x1080 screen space and hides itself after 5 s
 * without movement and on pad or keyboard input (configurable); any mouse
 * movement brings it back. Header-only.
 *
 *   pin_pointer_show(1);
 *   ...each frame:
 *   struct pin_pointer_state ps;
 *   if (pin_pointer_get(&ps) == 0 && ps.visible) hover(ps.x, ps.y);
 *   ...on PIN_EV_MOUSE_BUTTON (code 0, value 1): click(ps.x, ps.y)
 *
 * Games usually draw their own or use the relative PIN_EV_MOUSE_MOVE events.
 *
 * These are ABI entries at the proposal stage (Pi400ConsoleProject
 * docs/pointer.md, 112..115). Until pin_abi.h has them this header calls them
 * by table position; on a kernel without them every call returns PIN_E_NOSYS.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_POINTER_H
#define PINSTANT_PIN_POINTER_H

#include <stdint.h>
#include <stddef.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PIN_POINTER_ON
#define PIN_POINTER_OFF 0
#define PIN_POINTER_ON  1
#define PIN_POINTER_HIDE_ON_PAD (1u << 0)   /* default on */
#define PIN_POINTER_HIDE_ON_KEY (1u << 1)   /* default on */
#define PIN_POINTER_NO_JELLY    (1u << 2)   /* no wobble */
#define PIN_POINTER_PLAIN       (1u << 3)   /* frosted only, no refraction */
struct pin_pointer_state {
    int32_t  x, y;            /* hotspot, 1920x1080 screen space */
    uint32_t buttons;         /* bit 0 left, 1 right, 2 middle */
    uint32_t visible;         /* drawn now (0 while auto-hidden) */
    uint32_t _pad[4];
};
struct pin_pointer_config {
    uint32_t size;            /* sizeof(struct pin_pointer_config) */
    uint32_t flags;           /* PIN_POINTER_HIDE_* | NO_JELLY | PLAIN */
    uint32_t idle_hide_ms;    /* 0 = never hide when still (default 5000) */
    uint32_t speed_pct;       /* mouse counts -> pixels (default 100) */
    uint32_t height_px;       /* arrow height 24..128, 0 = default (96) */
    uint32_t _pad[3];
};
#endif

#define PIN_POINTER_IX_SHOW    112
#define PIN_POINTER_IX_SET_POS 113
#define PIN_POINTER_IX_GET     114
#define PIN_POINTER_IX_CONFIG  115

static inline void *pin_pointer_entry_(unsigned ix)
{
    const struct pin_abi *a = __pin_abi;
    if (!a || a->size < 16u + 8u * (ix + 1u)) return 0;
    return ((void *const *)(const void *)((const char *)a + 16))[ix];
}

/* On (it appears when the mouse moves) or off. The pointer is yours while
 * you are on screen; it goes when you exit. */
static inline int pin_pointer_show(int on)
{
    int (*f)(uint32_t) = (int (*)(uint32_t))pin_pointer_entry_(PIN_POINTER_IX_SHOW);
    return f ? f(on ? 1u : 0u) : PIN_E_NOSYS;
}

/* Put it somewhere (a jump: no wobble). After pin_pointer_show. */
static inline int pin_pointer_set_pos(int x, int y)
{
    int (*f)(int32_t, int32_t) = (int (*)(int32_t, int32_t))pin_pointer_entry_(PIN_POINTER_IX_SET_POS);
    return f ? f(x, y) : PIN_E_NOSYS;
}

static inline int pin_pointer_get(struct pin_pointer_state *out)
{
    int (*f)(struct pin_pointer_state *) = (int (*)(struct pin_pointer_state *))pin_pointer_entry_(PIN_POINTER_IX_GET);
    return f ? f(out) : PIN_E_NOSYS;
}

/* Auto-hide rules, speed, size. After pin_pointer_show. */
static inline int pin_pointer_config(const struct pin_pointer_config *c)
{
    int (*f)(const struct pin_pointer_config *) =
        (int (*)(const struct pin_pointer_config *))pin_pointer_entry_(PIN_POINTER_IX_CONFIG);
    return f ? f(c) : PIN_E_NOSYS;
}

#ifdef __cplusplus
}
#endif
#endif
