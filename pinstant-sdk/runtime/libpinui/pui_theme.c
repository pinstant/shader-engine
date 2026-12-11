// pui_theme.c - libpinui: the default palettes (same rules as the console's
// guest.c) and the console's theme when the kernel offers it.
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#include <stdio.h>
#include <string.h>
#include "pui_int.h"

static uint32_t mix(uint32_t a, uint32_t b, int t256)
{
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) {
        int ca = (a >> s) & 255, cb = (b >> s) & 255;
        o |= (uint32_t)(ca + (cb - ca) * t256 / 256) << s;
    }
    return o;
}
static int luma(uint32_t c) { return (int)((((c >> 16) & 255) * 54 + ((c >> 8) & 255) * 183 + (c & 255) * 19) >> 8); }

void pui_theme_default(struct pui_theme *t, int mode, uint32_t accent)
{
    memset(t, 0, sizeof *t);
    t->size = sizeof *t;
    t->mode = mode == PUI_THEME_LIGHT ? PUI_THEME_LIGHT : PUI_THEME_DARK;
    accent &= 0xFFFFFF;
    uint32_t *c = t->color;
    if (t->mode == PUI_THEME_DARK) {
        c[PUI_C_BG] = 0x17141C; c[PUI_C_SURFACE] = 0x25212B; c[PUI_C_RAISED] = 0x39333F;
        c[PUI_C_LINE] = 0x4A4351; c[PUI_C_TEXT] = 0xF5F2F7; c[PUI_C_TEXT_DIM] = 0xB8B2C0;
        c[PUI_C_ACCENT] = accent;
        c[PUI_C_ACCENT_HI] = mix(accent, 0xFFFFFF, 72);
        c[PUI_C_ACCENT_LO] = mix(accent, 0x000000, 90);
        c[PUI_C_FOCUS_GAP] = 0x0D0B10;
        c[PUI_C_SCRIM] = 0x99000000u;
    } else {
        c[PUI_C_BG] = 0xF7F5F9; c[PUI_C_SURFACE] = 0xFFFFFF; c[PUI_C_RAISED] = 0xEBE7EF;
        c[PUI_C_LINE] = 0xD6D0DC; c[PUI_C_TEXT] = 0x17141C; c[PUI_C_TEXT_DIM] = 0x5D5666;
        c[PUI_C_ACCENT] = luma(accent) > 170 ? mix(accent, 0x000000, 80) : accent;
        c[PUI_C_ACCENT_HI] = mix(c[PUI_C_ACCENT], 0x000000, 40);
        c[PUI_C_ACCENT_LO] = mix(c[PUI_C_ACCENT], 0x000000, 100);
        c[PUI_C_FOCUS_GAP] = 0xFFFFFF;
        c[PUI_C_SCRIM] = 0x66000000u;
    }
    c[PUI_C_ON_ACCENT] = luma(c[PUI_C_ACCENT]) > 160 ? 0x0D0B10 : 0xFFFFFF;
    c[PUI_C_SUCCESS] = 0x48C78E; c[PUI_C_WARNING] = 0xF2B84B; c[PUI_C_ERROR] = 0xF06464; c[PUI_C_INFO] = 0x65A9EF;
    for (int i = 0; i < PUI_C_COUNT; i++) if (i != PUI_C_SCRIM) c[i] |= 0xFF000000u;
    t->radius = 16;
    t->focus_ring = 3;
    t->text_scale = 100;
    snprintf(t->font, sizeof t->font, "%s", "Plus Jakarta Sans");
}

#ifndef PUI_HOST
#include <stddef.h>
#include <pinstant/pin.h>
#include <pinstant/pin_micro.h>
int pui_theme_system(struct pui_theme *t)
{
#ifdef PIN_THEME_DARK                           /* ABI with theme_get (proposed rc8) */
    const struct pin_abi *a = pin_abi();
    if (a && a->size >= offsetof(struct pin_abi, theme_get) + sizeof(void *) && a->theme_get) {
        struct pin_theme pt;
        memset(&pt, 0, sizeof pt);
        pt.size = sizeof pt;
        if (a->theme_get(&pt) == 0 && pt.size >= offsetof(struct pin_theme, radius)) {
            pui_theme_default(t, PUI_THEME_DARK, PUI_ACCENT_DEFAULT);
            memcpy(t, &pt, pt.size < sizeof *t ? pt.size : sizeof *t);
            t->size = sizeof *t;
            return 0;
        }
    }
#else                                           /* not in pin_abi.h yet: by table position (pin_micro.h) */
    int (*get)(void *) = (int (*)(void *))pin_micro_entry_(PIN_MICRO_IX_THEME_GET);
    if (get) {
        struct pui_theme pt;                    /* the same 128-byte layout as struct pin_theme */
        memset(&pt, 0, sizeof pt);
        pt.size = sizeof pt;
        if (get(&pt) == 0 && pt.size >= 8 + 4 * PUI_C_COUNT) {
            pui_theme_default(t, PUI_THEME_DARK, PUI_ACCENT_DEFAULT);
            memcpy(t, &pt, pt.size < sizeof *t ? pt.size : sizeof *t);
            t->size = sizeof *t;
            return 0;
        }
    }
#endif
    pui_theme_default(t, PUI_THEME_DARK, PUI_ACCENT_DEFAULT);
    return -1;
}
#endif
