#version 450
// pgl fx BLUR_UP: one doubling step of a dual-filter blur (8 lookups): four taps at
// twice the offset on the axes, four on the diagonals weighted 2.
//   v_uv = source coordinates, v_col = multiplier (1 = plain)
// C twin: pgl_fx_ref.h pgl_fx_ref_blur_up().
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
    vec2 h = p.a.xy;
    vec4 s = texture(tex, v_uv + vec2(-h.x * 2.0, 0.0));
    s += texture(tex, v_uv + vec2(h.x * 2.0, 0.0));
    s += texture(tex, v_uv + vec2(0.0, -h.y * 2.0));
    s += texture(tex, v_uv + vec2(0.0, h.y * 2.0));
    vec4 t = texture(tex, v_uv + vec2(-h.x, h.y));
    t += texture(tex, v_uv + vec2(h.x, h.y));
    t += texture(tex, v_uv + vec2(-h.x, -h.y));
    t += texture(tex, v_uv + vec2(h.x, -h.y));
    o = (s + t * 2.0) * (1.0 / 12.0) * v_col;
}
