/*
 * pin_media.h - the OS media session ("Now Playing"). Header-only.
 *
 * An app that plays media registers a session; the mini-dash shows a card
 * with its title, art and controls, and sends the user's presses back as
 * commands (ABI entries media_session_* / media_command*, rc12; console
 * docs/media-session.md).
 *
 *   struct pin_media_info mi = { .size = sizeof mi, .state = PIN_MEDIA_PLAYING,
 *       .caps = PIN_MEDIA_CAN_PAUSE | PIN_MEDIA_CAN_SEEK, .volume = -1 };
 *   pin_media_set_text(mi.title, sizeof mi.title, "Track");
 *   mi.duration_ms = 215000; mi.position_ms = 0;
 *   pin_media_update(&mi);                    // again on every state / track change
 *   ...
 *   on PIN_EV_MEDIA_COMMAND (or in a background tick):
 *       struct pin_media_cmd c;
 *       while (pin_media_take(&c, NULL, 0) == 1)
 *           switch (c.cmd) { case PIN_MEDIA_CMD_TOGGLE: ...; case PIN_MEDIA_CMD_SEEK: c.arg ms ... }
 *   pin_media_end();                          // also done when you exit
 *
 * Rules:
 * - The OS advances position_ms while PLAYING; call update again after a
 *   seek, a pause or a stall (BUFFERING), not every frame.
 * - Art is ARGB, at most 128x128, copied by the call; art = NULL keeps the
 *   last one, PIN_MEDIA_F_ART_CLEAR drops it.
 * - Only shells and the session's own app may send commands; others get
 *   PIN_E_ACCES.
 * - On a kernel without these entries every call returns PIN_E_NOSYS.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_MEDIA_H
#define PINSTANT_PIN_MEDIA_H

#include <stdint.h>
#include <stddef.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copy a NUL-terminated UTF-8 string into a fixed field, cutting at a
 * character boundary. */
static inline void pin_media_set_text(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (!cap) return;
    if (src) while (src[n] && n + 1 < cap) n++;
    if (src && src[n]) while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    for (size_t i = 0; i < n; i++) dst[i] = src[i];
    dst[n] = 0;
}

static inline int pin_media_update(const struct pin_media_info *info)
{
    if (!PIN_ABI_HAS(__pin_abi, media_session_update)) return PIN_E_NOSYS;
    return __pin_abi->media_session_update(info);
}

static inline int pin_media_end(void)
{
    if (!PIN_ABI_HAS(__pin_abi, media_session_end)) return PIN_E_NOSYS;
    return __pin_abi->media_session_end();
}

/* which: PIN_MEDIA_ACTIVE or PIN_MEDIA_OWN_APP. Set out->size (and art_out /
 * art_cap for the art) first. */
static inline int pin_media_get(uint32_t which, struct pin_media_status *out)
{
    if (!PIN_ABI_HAS(__pin_abi, media_session_get)) return PIN_E_NOSYS;
    return __pin_abi->media_session_get(which, out);
}

static inline int pin_media_command(uint32_t cmd, int64_t arg)
{
    if (!PIN_ABI_HAS(__pin_abi, media_command)) return PIN_E_NOSYS;
    return __pin_abi->media_command(cmd, arg, NULL, 0);
}

/* PIN_MEDIA_CMD_CUSTOM to your own app: up to PIN_MEDIA_CUSTOM_MAX bytes. */
static inline int pin_media_custom(const void *data, uint32_t len)
{
    if (!PIN_ABI_HAS(__pin_abi, media_command)) return PIN_E_NOSYS;
    return __pin_abi->media_command(PIN_MEDIA_CMD_CUSTOM, 0, data, len);
}

/* Owner: 1 = a command was taken (CUSTOM data copied to data, up to cap;
 * out->len is its full size), 0 = none waiting. */
static inline int pin_media_take(struct pin_media_cmd *out, void *data, uint32_t cap)
{
    if (!PIN_ABI_HAS(__pin_abi, media_command_take)) return PIN_E_NOSYS;
    return __pin_abi->media_command_take(out, data, cap);
}

#ifdef __cplusplus
}
#endif

#endif /* PINSTANT_PIN_MEDIA_H */
