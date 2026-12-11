// pui_int.h - libpinui internals. SPDX-License-Identifier: MIT
#ifndef PUI_INT_H
#define PUI_INT_H
#include <pinstant/pinui.h>

struct pui_glyph { int16_t x, y, w, h, ox, oy; int32_t adv64; };   // adv in 1/64 px
struct pui_face { int px, ascent, descent; struct pui_glyph g[96]; };
extern const int pui_atlas_w, pui_atlas_h;
extern const struct pui_face pui_faces[PUI_FONT_COUNT];
extern const unsigned char pui_atlas[];

static inline uint32_t pui_over(uint32_t d, uint32_t s, unsigned cov)
{
    unsigned sa = ((s >> 24) * cov + 127) / 255;
    if (!sa) return d;
    if (sa == 255) return s | 0xFF000000u;
    unsigned da = d >> 24;
    unsigned dw = da * (255 - sa) / 255;              // destination weight
    unsigned oa = sa + dw;
    uint32_t o = oa << 24;
    for (int sh = 0; sh < 24; sh += 8) {
        unsigned sc = (s >> sh) & 255, dc = (d >> sh) & 255;
        o |= ((sc * sa + dc * dw + oa / 2) / oa) << sh;
    }
    return o;
}
#endif
