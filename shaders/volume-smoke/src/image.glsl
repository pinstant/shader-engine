// Volume Smoke - image
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// Marches a ray through the unit cube that holds the smoke. iChannel0 = the volume pass.

void mainImage(out vec4 fragColor, in vec2 fragCoord)
{
    vec2 uv = (fragCoord * 2.0 - iResolution.xy) / iResolution.y;
    float a = iTime * 0.1;
    vec3 ro = vec3(0.5) + vec3(sin(a) * 1.5, 0.35, cos(a) * 1.5);
    vec3 fw = normalize(vec3(0.5) - ro), rt = normalize(cross(fw, vec3(0.0, 1.0, 0.0))), up = cross(rt, fw);
    vec3 rd = normalize(fw * 1.7 + rt * uv.x + up * uv.y);

    vec3 col = mix(vec3(0.015, 0.02, 0.035), vec3(0.0), 0.5 + 0.5 * uv.y);
    vec3 t0 = (vec3(0.0) - ro) / rd, t1 = (vec3(1.0) - ro) / rd;        // the box 0..1
    vec3 lo = min(t0, t1), hi = max(t0, t1);
    float tn = max(max(lo.x, lo.y), max(lo.z, 0.0)), tf = min(min(hi.x, hi.y), hi.z);
    if (tf > tn) {
        const int STEPS = 40;
        float dt = (tf - tn) / float(STEPS), trans = 1.0;
        vec3 sum = vec3(0.0);
        for (int i = 0; i < STEPS; i++) {
            vec4 s = texture(iChannel0, ro + rd * (tn + (float(i) + 0.5) * dt));
            float k = s.a * dt * 5.0;
            sum += trans * s.rgb * dt * 5.0;
            trans *= exp(-k);
        }
        col = col * trans + sum;
    }
    col = col / (1.0 + col);
    fragColor = vec4(pow(col, vec3(0.4545)), 1.0);
}
