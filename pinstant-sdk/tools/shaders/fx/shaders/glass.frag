#version 450
// pgl fx GLASS: a frosted panel. tex is the shape mask (alpha; the caller's
// rounded-rectangle atlas, so the mesh is the one it draws without the effect),
// tex2 the blurred backdrop (pgl_fx_backdrop). Blended premultiplied-over.
//   v_uv  = mask coordinates
//   v_col = (backdrop u, backdrop v, opacity, extra light at this vertex)
// C twin: pgl_fx_ref.h pgl_fx_ref_glass().
// Original work. SPDX-License-Identifier: MIT. Copyright (c) 2026 The Pinstant SDK authors
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(set = 0, binding = 1) uniform sampler2D tex2;
layout(push_constant) uniform P {
    vec4 a;   // rgb added (tint * strength + lift), how much of the backdrop is kept
} p;
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_col;
layout(location = 0) out vec4 o;
void main()
{
    vec3 c = texture(tex2, v_col.xy).rgb * p.a.a + p.a.rgb + v_col.a;
    o = vec4(c, 1.0) * (texture(tex, v_uv).a * v_col.z);
}
