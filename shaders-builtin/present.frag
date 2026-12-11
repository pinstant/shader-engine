#version 450
// Scales the finished picture up to the output. The sampler (nearest or linear) is the package's choice.
layout(set = 0, binding = 1) uniform sampler2D src;
layout(push_constant) uniform P { vec4 d; };   // xy = 1 / output size
layout(location = 0) out vec4 o;
void main() {
    o = vec4(texture(src, gl_FragCoord.xy * d.xy).rgb, 1.0);
}
