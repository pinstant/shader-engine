// Cube Trails - common
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

// v turned by angle a around the unit axis k
vec3 turn(vec3 v, vec3 k, float a)
{
    float c = cos(a), s = sin(a);
    return v * c + cross(k, v) * s + k * dot(k, v) * (1.0 - c);
}

vec3 hue(float t)
{
    return 0.5 + 0.5 * cos(6.2831853 * (t + vec3(0.0, 0.33, 0.67)));
}
