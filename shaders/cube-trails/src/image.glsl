// Cube Trails - image
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// Looks at the cube map from inside, past a mirror ball. iChannel0 = the cubemap pass.

void mainImage(out vec4 fragColor, in vec2 fragCoord)
{
    vec2 uv = (fragCoord * 2.0 - iResolution.xy) / iResolution.y;
    float a = iTime * 0.08;
    vec3 ro = vec3(sin(a) * 3.2, 0.6 * sin(iTime * 0.05), cos(a) * 3.2);
    vec3 fw = normalize(-ro), rt = normalize(cross(fw, vec3(0.0, 1.0, 0.0))), up = cross(rt, fw);
    vec3 rd = normalize(fw * 1.6 + rt * uv.x + up * uv.y);

    vec3 col = texture(iChannel0, rd).rgb;
    float b = dot(ro, rd), c = dot(ro, ro) - 1.0, h = b * b - c;     // unit ball at the origin
    if (h > 0.0) {
        vec3 n = normalize(ro + rd * (-b - sqrt(h)));
        float fres = 0.55 + 0.45 * pow(1.0 - max(dot(n, -rd), 0.0), 3.0);
        col = texture(iChannel0, reflect(rd, n)).rgb * fres + vec3(0.01, 0.012, 0.02);
    }
    col = col / (1.0 + col);                 // soft clip
    fragColor = vec4(pow(col, vec3(0.4545)), 1.0);
}
