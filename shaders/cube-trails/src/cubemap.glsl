// Cube Trails - cubemap pass
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// The cube map is the state: every frame it reads itself a little turned, fades,
// and five moving lights are added. iChannel0 = this pass (last frame).

void mainCubemap(out vec4 fragColor, in vec2 fragCoord, in vec3 rayOri, in vec3 rayDir)
{
    vec3 axis = normalize(vec3(sin(iTime * 0.11), 1.0, cos(iTime * 0.07)));
    vec3 col = texture(iChannel0, turn(rayDir, axis, -0.006)).rgb * 0.988;
    for (int i = 0; i < 5; i++) {
        float f = float(i);
        vec3 p = normalize(vec3(sin(iTime * (0.31 + 0.07 * f) + f * 2.1),
                                sin(iTime * (0.23 + 0.05 * f) + f * 1.3),
                                cos(iTime * (0.27 + 0.03 * f) + f * 4.7)));
        float d = 1.0 - dot(rayDir, p);
        col += hue(f / 5.0 + iTime * 0.01) * 0.000012 / (d * d + 0.00008);
    }
    fragColor = vec4(min(col, vec3(8.0)), 1.0);
}
