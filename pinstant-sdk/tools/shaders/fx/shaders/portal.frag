#version 450
// pgl fx PORTAL: a ring of smoke round a rounded rectangle (focus highlight).
// Drawn on a band mesh round the outline (pgl_fx_portal_ring builds it), blended
// premultiplied-over (GL_ONE, GL_ONE_MINUS_SRC_ALPHA).
//   v_uv  = (arc position round the outline 0..1, distance outside the outline in px)
//   v_col = (trail 0..1: how much this side trails behind a moving ring,
//            strength 0..1, body scale, 1)
// Everything that is the same for every pixel is worked out on the CPU
// (pgl_fx_portal_pack) and arrives as push constants; the C twin of this file is
// pgl_fx_ref.h pgl_fx_ref_portal(). Four lookups of a tileable noise texture.
// Original work. SPDX-License-Identifier: MIT. Copyright (c) 2026 The Pinstant SDK authors
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(push_constant) uniform P {
    vec4 a;   // n1, n2, n3 (whole noise periods round the outline), 1 / (thick * 5)
    vec4 b;   // reach lookup: u offset, v;  warp lookup: u offset, v offset
    vec4 c;   // body lookups: c1 u offset, c1 v offset, c2 u offset, c2 v offset
    vec4 d;   // 1 / wisp, 1 / (thick * 4.5), 1 / (thick * 2.6), pulse phase
    vec4 e;   // thick, erosion, extra reach (dissolve), 1 / (thick * 0.42)
    vec4 f;   // near colour * intensity (rgb), smoke opacity
    vec4 g;   // far colour * intensity (rgb), core line strength
    vec4 h;   // core line colour (rgb), halo strength
} p;
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_col;
layout(location = 0) out vec4 o;

void main()
{
    float u = v_uv.x, d = v_uv.y;
    float dd = max(d, 0.0);

    // slow and large: how far the smoke reaches at this point of the outline
    float reachN = texture(tex, vec2(u * p.a.x + p.b.x, p.b.y)).r;
    // curls
    vec2 warp = texture(tex, vec2(u * p.a.y + p.b.z, dd * p.a.w + p.b.w)).gb - 0.5;
    // body: long along the outline, thin across it, sheared so strands peel away
    float shear = dd * p.d.x;
    float f1 = texture(tex, vec2(u * p.a.y + shear * 0.55 + warp.x * 0.30 + p.c.x,
                                 dd * p.d.y + warp.y * 0.35 + p.c.y)).r;
    float f2 = texture(tex, vec2(u * p.a.z - shear * 0.35 + warp.y * 0.40 + p.c.z,
                                 dd * p.d.z - warp.x * 0.30 + p.c.w)).a;
    float smoke = f1 * 0.60 + f2 * 0.40;
    float strand = clamp(1.0 - abs(f1 - f2) * 3.2, 0.0, 1.0);
    strand *= strand;

    // a soft pulse travelling round the ring
    float pulse = 0.5 + 0.5 * cos(6.2831853 * (u - p.d.w));
    pulse = pulse * pulse * pulse;

    float reach = p.e.x * (0.30 + 2.1 * reachN * reachN + 0.45 * pulse + 2.5 * v_col.x + p.e.z);
    float env = exp(-dd / reach);
    // near the outline the smoke is solid, further out only the noise peaks survive
    float x = (env - (1.0 - smoke) * (0.62 + p.e.y) * (1.0 - env * 0.5)) * (1.0 / 0.55);
    x = clamp(x, 0.0, 1.0);
    float dens = x * x * (3.0 - 2.0 * x);
    dens *= (0.62 + 0.55 * strand * (1.0 - env * 0.6) + 0.20 * pulse) * v_col.z;

    float core = exp(-abs(d - 1.2) * (1.0 / 0.9)) * p.g.a;     // the crisp line that says "this one"
    float halo = exp(-dd * p.e.w) * p.h.a;                      // tight glow, the old footprint

    float body = dens + halo;
    vec3 col = mix(p.g.rgb, p.f.rgb, clamp(env * 1.3 - 0.05, 0.0, 1.0)) * body + p.h.rgb * core;
    float alpha = min(body * p.f.a + core * 0.9, 0.92);
    float edge = exp(min(d, 0.0) * 0.625) * v_col.y * v_col.w;  // nothing over the element itself
    o = vec4(col, alpha) * edge;
}
