#version 450
// pgl fx BLUR_DOWN: one halving step of a dual-filter blur (5 lookups): the centre
// weighted 4 and four diagonal taps.
//   v_uv = source coordinates, v_col = multiplier (1 = plain)
// C twin: pgl_fx_ref.h pgl_fx_ref_blur_down().
// Original work. SPDX-License-Identifier: MIT. Copyright (c) 2026 The Pinstant SDK authors
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(push_constant) uniform P {
    vec4 a;   // tap offset in texture coordinates: x, y (down: one source texel; up: half)
} p;
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_col;
layout(location = 0) out vec4 o;
void main()
{
    vec4 s = texture(tex, v_uv) * 4.0;
    s += texture(tex, v_uv + p.a.xy);
    s += texture(tex, v_uv - p.a.xy);
    s += texture(tex, v_uv + vec2(p.a.x, -p.a.y));
    s += texture(tex, v_uv - vec2(p.a.x, -p.a.y));
    o = s * 0.125 * v_col;
}
