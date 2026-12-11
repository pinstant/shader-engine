/*
 * pin_micro.h - microapp extras: toasts, the background tick, badges,
 * "notify at", the open argument. Header-only.
 *
 * These are rc8 ABI entries still at the proposal stage (Pi400ConsoleProject
 * docs/modal-apps-abi.patch). Until pin_abi.h has them, this header calls
 * them by their position in the table, and only when the kernel's table is
 * long enough: on a kernel without them every call returns PIN_E_NOSYS and
 * your app still works (no toast, no background tick). Once pin_abi.h has
 * them the same calls go through the named fields.
 *
 *   int pin_main(int argc, char **argv) {
 *       if (pin_micro_is_background())          // "background": true in the manifest
 *           return pin_micro_background(tick);  // never returns
 *       const char *open = pin_micro_open_arg(argc, argv);   // from a toast
 *       ...
 *       pin_toast_post(0, "Bob: are you there?", 0, "self", "conv=bob");
 *   }
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_MICRO_H
#define PINSTANT_PIN_MICRO_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PIN_LAUNCH_BACKGROUND
#define PIN_LAUNCH_BACKGROUND 9
#endif
#ifndef PIN_EV_OPEN_ROUTE
#define PIN_EV_OPEN_ROUTE 41
#endif
#ifndef PIN_TOAST_HIGH
#define PIN_TOAST_HIGH     (1u << 0)
#define PIN_TOAST_NO_OPEN  (1u << 1)
struct pin_toast {
    uint32_t size, flags;
    const char *title, *body;
    const uint32_t *icon;
    uint32_t icon_w, icon_h;
    const char *action_target;
    const char *action_arg;
};
#endif

/* Table positions of the rc8 entries (after the 96 of rc7). */
#define PIN_MICRO_IX_THEME_GET        98
#define PIN_MICRO_IX_BADGE            99
#define PIN_MICRO_IX_NOTIFY_AT        100
#define PIN_MICRO_IX_BACKGROUND       101
#define PIN_MICRO_IX_TOAST            102

static inline void *pin_micro_entry_(unsigned ix)
{
    const struct pin_abi *a = __pin_abi;
    if (!a || a->size < 16u + 8u * (ix + 1u)) return 0;
    return ((void *const *)(const void *)((const char *)a + 16))[ix];
}

/* Started by the console as the background instance (PIN_LAUNCH_BACKGROUND)? */
static inline int pin_micro_is_background(void)
{
    const struct pin_boot *b = pin_boot_info();
    return b && b->launch_reason == PIN_LAUNCH_BACKGROUND;
}

/* The background instance: hand the kernel your tick. Never returns (on a
 * kernel without background ticks it returns PIN_E_NOSYS: just exit). The
 * tick runs on the console's schedule, at most every 10 frames for 2 ms plus
 * spare time; return nonzero to ask for more. No drawing, input or files in
 * it: network, time, memory, badges, toasts. */
static inline int pin_micro_background(int (*tick)(uint32_t budget_us))
{
    int (*f)(int (*)(uint32_t)) = (int (*)(int (*)(uint32_t)))pin_micro_entry_(PIN_MICRO_IX_BACKGROUND);
    return f ? f(tick) : PIN_E_NOSYS;
}

/* Show a toast. title NULL = your app's title. target "self" (+ arg): Home
 * on it opens you over the mini-dash with pin_micro_open_arg() = arg; NULL =
 * no action. 0 queued, 1 merged, PIN_E_BUSY dropped (DND / muted), < 0 error. */
static inline int pin_toast_post(const char *title, const char *body, uint32_t flags,
                                 const char *target, const char *arg)
{
    int (*f)(const struct pin_toast *) = (int (*)(const struct pin_toast *))pin_micro_entry_(PIN_MICRO_IX_TOAST);
    if (!f) return PIN_E_NOSYS;
    struct pin_toast t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    t.flags = flags;
    t.title = title;
    t.body = body;
    t.action_target = target;
    t.action_arg = arg;
    return f(&t);
}

/* Your badge on the mini-dash tile (0, NULL clears). */
static inline int pin_micro_badge(uint32_t count, const char *text)
{
    int (*f)(uint32_t, const char *) = (int (*)(uint32_t, const char *))pin_micro_entry_(PIN_MICRO_IX_BADGE);
    return f ? f(count, text) : PIN_E_NOSYS;
}

/* At pin_time_us() >= when_us the console raises your badge and shows a
 * toast (action "self", arg "alarm"); 0 cancels. */
static inline int pin_micro_notify_at(uint64_t when_us, const char *text)
{
    int (*f)(uint64_t, const char *) = (int (*)(uint64_t, const char *))pin_micro_entry_(PIN_MICRO_IX_NOTIFY_AT);
    return f ? f(when_us, text) : PIN_E_NOSYS;
}

/* Opened from one of your toasts: its action arg ("conv=bob"), else NULL. */
static inline const char *pin_micro_open_arg(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (argv[i] && !strncmp(argv[i], "open=", 5)) return argv[i] + 5;
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif
