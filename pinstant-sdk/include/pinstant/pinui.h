/* pinui.h - a tiny UI kit for modal apps and microapps (docs/modal-apps.md).
 *
 * Software rendering into an ARGB8888 window that the console shows over
 * the dashboard (modal apps) or the mini-dash (microapps), in the
 * dashboard's own theme. Immediate mode: every frame you call the widget
 * functions in drawing order; the kit keeps focus, moves it with the
 * d-pad / arrows / stick (spatial: the nearest control in that direction)
 * and tells you when a control was activated (A / Enter).
 *
 *   struct pui_window win;  struct pui_theme th;  struct pui_input in;  struct pui ui;
 *   pui_theme_system(&th);
 *   pui_window_open(&win, 640, 720);
 *   pui_input_reset(&in);
 *   for (;;) {
 *       struct pin_event ev;
 *       while (pin_abi()->event_poll(&ev, 1) == 1) pui_input_event(&in, &ev);
 *       if (in.quit || (in.nav & PUI_NAV_BACK)) break;
 *       pui_begin(&ui, &win.canvas, &th, &in);
 *       pui_window_frame(&ui, "Title");
 *       if (pui_button(&ui, 1, 40, 120, 200, 64, "Hello", PUI_PRIMARY)) ...;
 *       if (pui_end(&ui) || in.nav) pui_window_present(&win); else pui_window_idle(&win);
 *       pui_input_frame(&in);
 *   }
 *
 * Link with "libs": ["pinui"]. The drawing and widget parts need no kernel
 * (they build on a PC for tests); only pui_window_* and pui_theme_system
 * call the ABI.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 * The built-in faces are Plus Jakarta Sans (SIL OFL 1.1, games/fonts/OFL.txt).
 */
#ifndef PINSTANT_PINUI_H
#define PINSTANT_PINUI_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- theme */
/* Same layout as the console's struct pin_theme (theme_get, proposed for
 * ABI 1.0-rc8). Colours are 0xAARRGGBB; alpha 0xFF except PUI_C_SCRIM. */
enum {
    PUI_C_BG = 0, PUI_C_SURFACE, PUI_C_RAISED, PUI_C_LINE, PUI_C_TEXT, PUI_C_TEXT_DIM,
    PUI_C_ACCENT, PUI_C_ACCENT_HI, PUI_C_ACCENT_LO, PUI_C_ON_ACCENT,
    PUI_C_SUCCESS, PUI_C_WARNING, PUI_C_ERROR, PUI_C_INFO, PUI_C_SCRIM, PUI_C_FOCUS_GAP,
    PUI_C_COUNT = 16
};
#define PUI_THEME_DARK  0
#define PUI_THEME_LIGHT 1
#define PUI_THEME_REDUCE_MOTION 1u
struct pui_theme {
    uint32_t size;
    uint32_t mode;                   /* PUI_THEME_DARK / _LIGHT */
    uint32_t color[PUI_C_COUNT];
    uint32_t radius;                 /* corner radius (px) */
    uint32_t focus_ring;             /* focus ring width (px) */
    uint32_t text_scale;             /* percent; 100 = design sizes */
    uint32_t flags;                  /* PUI_THEME_REDUCE_MOTION */
    char     font[32];
    uint32_t _reserved[2];
};
#define PUI_ACCENT_DEFAULT 0xA32258u /* Raspberry */
void pui_theme_default(struct pui_theme *t, int mode, uint32_t accent_rgb);
/* The console's current theme. 0 = from the console; -1 = it can't tell
 * (older kernel): the dark Raspberry default was filled in. */
int  pui_theme_system(struct pui_theme *t);

/* ---------------------------------------------------------------- canvas */
struct pui_canvas {
    uint32_t *px;                    /* ARGB8888, NOT premultiplied */
    int w, h, stride;                /* stride in pixels */
    int cx0, cy0, cx1, cy1;          /* clip rectangle */
};
void pui_canvas_init(struct pui_canvas *c, uint32_t *px, int w, int h, int stride);
void pui_clip(struct pui_canvas *c, int x, int y, int w, int h);    /* intersect */
void pui_unclip(struct pui_canvas *c);
void pui_clear(struct pui_canvas *c, uint32_t argb);                /* set, no blending (0 = transparent) */
void pui_rect(struct pui_canvas *c, int x, int y, int w, int h, uint32_t argb);
void pui_rrect(struct pui_canvas *c, int x, int y, int w, int h, int r, uint32_t argb);          /* anti-aliased */
void pui_ring(struct pui_canvas *c, int x, int y, int w, int h, int r, int thick, uint32_t argb); /* outline */

enum { PUI_FONT_CAPTION = 0, PUI_FONT_BODY, PUI_FONT_TITLE, PUI_FONT_DISPLAY, PUI_FONT_COUNT };
/* CAPTION 20 px, BODY 26, TITLE 36 (ASCII); DISPLAY 72 (digits . , : + - = % ( ) / * and "Error inf"). */
int  pui_text(struct pui_canvas *c, int font, int x, int baseline, const char *s, uint32_t argb);  /* width */
int  pui_text_width(int font, const char *s);
int  pui_font_ascent(int font);
int  pui_font_line(int font);        /* ascent + descent */
/* Centred in the box (vertically on the cap height). */
void pui_text_center(struct pui_canvas *c, int font, int x, int y, int w, int h, const char *s, uint32_t argb);

/* ---------------------------------------------------------------- input */
#define PUI_NAV_UP    (1u << 0)
#define PUI_NAV_DOWN  (1u << 1)
#define PUI_NAV_LEFT  (1u << 2)
#define PUI_NAV_RIGHT (1u << 3)
#define PUI_NAV_OK    (1u << 4)      /* A, Enter */
#define PUI_NAV_BACK  (1u << 5)      /* B, Escape */
#define PUI_NAV_ERASE (1u << 6)      /* X, Backspace */
#define PUI_NAV_ALT   (1u << 7)      /* Y */
#define PUI_NAV_MENU  (1u << 8)      /* Start */
#define PUI_NAV_PREV  (1u << 9)      /* LB, Shift+Tab */
#define PUI_NAV_NEXT  (1u << 10)     /* RB, Tab */
#define PUI_NAV_DIRS  (PUI_NAV_UP | PUI_NAV_DOWN | PUI_NAV_LEFT | PUI_NAV_RIGHT)
struct pin_event;
struct pui_input {
    /* this frame (pui_input_frame clears them) */
    uint32_t nav;                    /* PUI_NAV_* pressed (keyboard repeats included) */
    char     text[32];               /* printable characters typed (keyboard), NUL-terminated */
    int      ntext;
    int      quit;                   /* QUIT_REQUEST or card removed: save and exit */
    int      changed;                /* anything at all happened (redraw) */
    /* state */
    int      stick_dir;              /* last left-stick direction bit (0 = centred) */
    int      sx, sy;
    int      paused;
};
void pui_input_reset(struct pui_input *in);
void pui_input_event(struct pui_input *in, const struct pin_event *ev);
void pui_input_frame(struct pui_input *in);
/* What the console's character for HID usage `hid` is (US layout), or 0. */
int  pui_hid_char(int hid, int shift);

/* ---------------------------------------------------------------- widgets */
#define PUI_PRIMARY 1u               /* accent-filled button */
#define PUI_QUIET   2u               /* no fill until focused */
#define PUI_MAX_ITEMS 96
struct pui {
    struct pui_canvas *c;
    const struct pui_theme *t;
    struct pui_input *in;
    uint32_t focus;                  /* id of the focused control (0 = none yet) */
    uint32_t used;                   /* nav bits a control consumed this frame */
    int n;
    struct { uint32_t id; int16_t x, y, w, h; } it[PUI_MAX_ITEMS];
    int focus_seen;
};
void     pui_begin(struct pui *u, struct pui_canvas *c, const struct pui_theme *t, struct pui_input *in);
/* Moves the focus. 1 = it moved (draw again so the ring follows). */
int      pui_end(struct pui *u);
void     pui_set_focus(struct pui *u, uint32_t id);
/* Window background (rounded, theme BG) with an optional title; returns the
 * y where content starts. */
int      pui_window_frame(struct pui *u, const char *title);
/* Focus ring around a box (theme accent-hi, with the gap colour inside). */
void     pui_focus_ring(struct pui *u, int x, int y, int w, int h, int r);
/* Controls: id != 0, unique. Return 1 when activated this frame. */
int      pui_button(struct pui *u, uint32_t id, int x, int y, int w, int h, const char *label, uint32_t flags);
int      pui_button_font(struct pui *u, uint32_t id, int x, int y, int w, int h, const char *label, uint32_t flags, int font);
/* Vertical list: up/down move *sel (and scroll *top) while focused;
 * returns the activated index or -1. */
int      pui_list(struct pui *u, uint32_t id, int x, int y, int w, int h, int row_h,
                  const char *const *items, int n, int *sel, int *top);
/* One-line text field: typing appends, Erase/Backspace deletes. Returns 1
 * if buf changed. */
int      pui_field(struct pui *u, uint32_t id, int x, int y, int w, int h, char *buf, int cap, const char *placeholder);

/* ---------------------------------------------------------------- window */
/* (console only) An ARGB window of w x h: drawn into canvas (cached RAM),
 * copied to a scanout buffer and committed by pui_window_present. The
 * console centres it; a modal app's window sits over the dimmed dashboard,
 * a microapp's over the mini-dash. */
struct pui_window {
    struct pui_canvas canvas;
    int w, h;
    uint32_t bo_handle[2];
    void *bo_map[2];
    uint64_t bo_size;
    int cur;
    int x, y, placed;                /* placed: at (x,y) instead of centred */
};
int  pui_window_open(struct pui_window *win, int w, int h);   /* 0 or PIN_E_* */
void pui_window_present(struct pui_window *win);              /* show the canvas (waits for the vblank) */
void pui_window_idle(struct pui_window *win);                 /* nothing changed: keep showing, wait a frame */
void pui_window_close(struct pui_window *win);

#ifdef __cplusplus
}
#endif
#endif
