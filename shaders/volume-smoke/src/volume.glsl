// Volume Smoke - volume pass
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// The 3D texture is the state: each voxel takes last frame's smoke from a little
// upstream of a swirling flow, fades, and three moving sources add colour.
// iChannel0 = this pass (last frame), repeat.
//
// Entry point as on shadertoy.com (checked against "jitter sand via writeable volume" by jt,
// view/f3GXzy, 2026-12-09): mainVolume(out vec4, in vec3 fragCoord). The volume's size is taken
// from textureSize, as that shader does, not from iResolution.

vec3 flow(vec3 p, float t)
{
    vec3 q = (p - 0.5) * 6.2831853;
    return vec3(sin(q.y + t * 0.7) + cos(q.z * 2.0 - t * 0.5),
                sin(q.z + t * 0.6) + cos(q.x * 2.0 + t * 0.4),
                sin(q.x - t * 0.8) + cos(q.y * 2.0 + t * 0.3));
}

void mainVolume(out vec4 voxel, in vec3 fragCoord)
{
    vec3 p = fragCoord / vec3(textureSize(iChannel0, 0));
    vec4 c = texture(iChannel0, p - flow(p, iTime * 0.5) * 0.0035) * 0.993;
    for (int i = 0; i < 3; i++) {
        float f = float(i);
        vec3 s = 0.5 + 0.3 * vec3(sin(iTime * 0.37 + f * 2.1), cos(iTime * 0.29 + f * 1.7), sin(iTime * 0.23 + f * 4.0));
        vec3 col = 0.5 + 0.5 * cos(6.2831853 * (f / 3.0 + iTime * 0.02 + vec3(0.0, 0.33, 0.67)));
        c += vec4(col, 1.0) * smoothstep(0.10, 0.0, length(p - s)) * 0.09;
    }
    voxel = min(c, vec4(4.0));
}
