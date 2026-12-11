// http://shadertoy.com/view/4XdXWS
// by spalmer
// CC0 1.0 Universal (CC0 1.0)
// To the extent possible under law, the author has waived all copyright and related or neighboring rights to this work.
// http://creativecommons.org/publicdomain/zero/1.0

void mainImage(out vec4 o, vec2 q)
{
    vec2 r = iResolution.xy;
    float f = fract(sin(q.y * 99.) * 77.), 
        p = mod(f * r.x / 5. * (55. + iTime), r.x);
    o = vec4(sqrt(f * (1. - abs(q.x - p))));
}
