// pui_widgets.c - libpinui immediate-mode controls and spatial focus.
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#include <string.h>
#include "pui_int.h"

#define C(k) (u->t->color[PUI_C_##k])
#define PAD 32

void pui_begin(struct pui *u, struct pui_canvas *c, const struct pui_theme *t, struct pui_input *in)
{
    u->c = c; u->t = t; u->in = in;
    u->n = 0; u->used = 0; u->focus_seen = 0;
}

void pui_set_focus(struct pui *u, uint32_t id) { u->focus = id; }

static int add(struct pui *u, uint32_t id, int x, int y, int w, int h)
{
    if (u->n < PUI_MAX_ITEMS) {
        u->it[u->n].id = id;
        u->it[u->n].x = (int16_t)x; u->it[u->n].y = (int16_t)y;
        u->it[u->n].w = (int16_t)w; u->it[u->n].h = (int16_t)h;
        u->n++;
    }
    if (u->focus == id) { u->focus_seen = 1; return 1; }
    return 0;
}

// press this frame, not yet used by a control
static int pressed(struct pui *u, uint32_t bit)
{
    if ((u->in->nav & bit) && !(u->used & bit)) { u->used |= bit; return 1; }
    return 0;
}

static int iabs(int v) { return v < 0 ? -v : v; }

int pui_end(struct pui *u)
{
    if (!u->n) return 0;
    if (!u->focus_seen) { u->focus = u->it[0].id; return 1; }
    int fi = 0;
    for (int i = 0; i < u->n; i++) if (u->it[i].id == u->focus) fi = i;
    uint32_t nav = u->in->nav & ~u->used;
    if (nav & (PUI_NAV_NEXT | PUI_NAV_PREV)) {
        int k = (fi + ((nav & PUI_NAV_NEXT) ? 1 : u->n - 1)) % u->n;
        u->focus = u->it[k].id;
        return 1;
    }
    uint32_t d = nav & PUI_NAV_DIRS;
    if (!d) return 0;
    const int fx0 = u->it[fi].x, fy0 = u->it[fi].y, fx1 = fx0 + u->it[fi].w, fy1 = fy0 + u->it[fi].h;
    int best = -1, best_score = 0x7fffffff;
    for (int i = 0; i < u->n; i++) {
        if (i == fi) continue;
        int x0 = u->it[i].x, y0 = u->it[i].y, x1 = x0 + u->it[i].w, y1 = y0 + u->it[i].h;
        int prim, sec;
        if (d & (PUI_NAV_LEFT | PUI_NAV_RIGHT)) {
            prim = (d & PUI_NAV_RIGHT) ? x0 - fx1 : fx0 - x1;
            if ((d & PUI_NAV_RIGHT) ? x0 < fx0 + 1 : x1 > fx1 - 1) continue;   // not that way
            sec = y1 <= fy0 ? fy0 - y1 : y0 >= fy1 ? y0 - fy1 : 0;          // 0 = rows overlap
            if (sec) sec += iabs((y0 + y1) - (fy0 + fy1)) / 2;
        } else {
            prim = (d & PUI_NAV_DOWN) ? y0 - fy1 : fy0 - y1;
            if ((d & PUI_NAV_DOWN) ? y0 < fy0 + 1 : y1 > fy1 - 1) continue;
            sec = x1 <= fx0 ? fx0 - x1 : x0 >= fx1 ? x0 - fx1 : 0;
            if (!sec) sec = iabs((x0 + x1) - (fx0 + fx1)) / 8;               // prefer the one straight below
            else sec += iabs((x0 + x1) - (fx0 + fx1)) / 2;
        }
        if (prim < 0) prim = 0;
        int score = prim + 3 * sec;
        if (score < best_score) { best_score = score; best = i; }
    }
    if (best < 0) return 0;
    u->focus = u->it[best].id;
    return 1;
}

void pui_focus_ring(struct pui *u, int x, int y, int w, int h, int r)
{
    int g = 3, t = (int)u->t->focus_ring;
    pui_ring(u->c, x - g, y - g, w + 2 * g, h + 2 * g, r + g, g, C(FOCUS_GAP));
    pui_ring(u->c, x - g - t, y - g - t, w + 2 * (g + t), h + 2 * (g + t), r + g + t, t, C(ACCENT_HI));
}

int pui_window_frame(struct pui *u, const char *title)
{
    struct pui_canvas *c = u->c;
    pui_clear(c, 0);
    int r = (int)u->t->radius * 3 / 2;
    pui_rrect(c, 0, 0, c->w, c->h, r, C(BG));
    pui_ring(c, 0, 0, c->w, c->h, r, 1, C(LINE));
    if (!title || !title[0]) return PAD;
    int base = PAD + pui_font_ascent(PUI_FONT_TITLE) - 6;
    pui_text(c, PUI_FONT_TITLE, PAD, base, title, C(TEXT));
    int y = base + 22;
    pui_rect(c, PAD, y, c->w - 2 * PAD, 1, C(LINE));
    return y + 24;
}

int pui_button_font(struct pui *u, uint32_t id, int x, int y, int w, int h, const char *label, uint32_t flags, int font)
{
    int f = add(u, id, x, y, w, h);
    int r = (int)u->t->radius;
    uint32_t bg = (flags & PUI_PRIMARY) ? C(ACCENT) : C(RAISED), fg = (flags & PUI_PRIMARY) ? C(ON_ACCENT) : C(TEXT);
    if (!(flags & PUI_QUIET) || f) pui_rrect(u->c, x, y, w, h, r, bg);
    if (label) pui_text_center(u->c, font, x, y, w, h, label, fg);
    if (f) pui_focus_ring(u, x, y, w, h, r);
    return f && pressed(u, PUI_NAV_OK);
}
int pui_button(struct pui *u, uint32_t id, int x, int y, int w, int h, const char *label, uint32_t flags)
{
    return pui_button_font(u, id, x, y, w, h, label, flags, PUI_FONT_BODY);
}

int pui_list(struct pui *u, uint32_t id, int x, int y, int w, int h, int row_h,
             const char *const *items, int n, int *sel, int *top)
{
    int f = add(u, id, x, y, w, h);
    int r = (int)u->t->radius;
    if (*sel >= n) *sel = n - 1;
    if (*sel < 0) *sel = 0;
    if (f && n) {
        if (*sel > 0 && pressed(u, PUI_NAV_UP)) (*sel)--;
        if (*sel < n - 1 && pressed(u, PUI_NAV_DOWN)) (*sel)++;
    }
    int vis = row_h > 0 ? h / row_h : 1;
    if (vis < 1) vis = 1;
    if (*sel < *top) *top = *sel;
    if (*sel >= *top + vis) *top = *sel - vis + 1;
    if (*top > n - vis) *top = n - vis;
    if (*top < 0) *top = 0;
    pui_rrect(u->c, x, y, w, h, r, C(SURFACE));
    struct pui_canvas save = *u->c;
    pui_clip(u->c, x, y, w, h);
    for (int i = *top; i < n && i < *top + vis + 1; i++) {
        int ry = y + (i - *top) * row_h;
        if (i == *sel) {
            pui_rrect(u->c, x + 6, ry + 4, w - 12, row_h - 8, r - 4, f ? C(RAISED) : C(SURFACE));
            pui_rrect(u->c, x + 6, ry + 12, 4, row_h - 24, 2, f ? C(ACCENT_HI) : C(LINE));
        }
        int base = ry + (row_h + pui_font_ascent(PUI_FONT_BODY) * 72 / 100) / 2;
        pui_text(u->c, PUI_FONT_BODY, x + 24, base, items[i], i == *sel || !f ? C(TEXT) : C(TEXT_DIM));
    }
    u->c->cx0 = save.cx0; u->c->cy0 = save.cy0; u->c->cx1 = save.cx1; u->c->cy1 = save.cy1;
    if (n > vis) {                                     // scroll thumb
        int th = h * vis / n, ty = y + (h - th) * *top / (n - vis);
        pui_rrect(u->c, x + w - 8, ty + 4, 4, th - 8, 2, C(LINE));
    }
    if (f) pui_focus_ring(u, x, y, w, h, r);
    return f && n && pressed(u, PUI_NAV_OK) ? *sel : -1;
}

int pui_field(struct pui *u, uint32_t id, int x, int y, int w, int h, char *buf, int cap, const char *placeholder)
{
    int f = add(u, id, x, y, w, h), changed = 0;
    int r = (int)u->t->radius;
    if (f) {
        int len = (int)strlen(buf);
        for (int i = 0; i < u->in->ntext && len < cap - 1; i++) { buf[len++] = u->in->text[i]; changed = 1; }
        buf[len] = 0;
        if (len && pressed(u, PUI_NAV_ERASE)) { buf[--len] = 0; changed = 1; }
    }
    pui_rrect(u->c, x, y, w, h, r, C(SURFACE));
    pui_ring(u->c, x, y, w, h, r, 1, f ? C(ACCENT_HI) : C(LINE));
    struct pui_canvas save = *u->c;
    pui_clip(u->c, x + 16, y, w - 32, h);
    int base = y + (h + pui_font_ascent(PUI_FONT_BODY) * 72 / 100) / 2;
    int tw = pui_text_width(PUI_FONT_BODY, buf), tx = x + 20;
    if (tw > w - 48) tx -= tw - (w - 48);              // keep the end (and the caret) in view
    if (buf[0]) pui_text(u->c, PUI_FONT_BODY, tx, base, buf, C(TEXT));
    else if (placeholder && !f) pui_text(u->c, PUI_FONT_BODY, tx, base, placeholder, C(TEXT_DIM));
    if (f) pui_rect(u->c, tx + tw + 2, base - pui_font_ascent(PUI_FONT_BODY) * 3 / 4, 2, pui_font_ascent(PUI_FONT_BODY) * 3 / 4 + 4, C(ACCENT_HI));
    u->c->cx0 = save.cx0; u->c->cy0 = save.cy0; u->c->cx1 = save.cx1; u->c->cy1 = save.cy1;
    if (f) pui_focus_ring(u, x, y, w, h, r);
    return changed;
}
