// CC0 - Happy Easter

/*
This came about when some vibe-coded terrain shader code got horribly messed up. 
I know, i know... AI is going to put us all out of business with crap code. 
I'm just starting out in GLSL, and studying generated code has been a good way to learn.

Rather than throw it away, I decided roll up my sleeves and modify it myself 
with what I've learned so far, and really lean in to the chocolate look. 

I'm pretty happy with how it looks (saved it from looking like something a lot less...appealing)

Happy Easter and many thanks to all Shadertoyers. 
You may not know it, but we learn a lot from your skills. I guess AI does too. 8-|
*/

#define zoomSpeed 0.4
#define rotationSpeed 0.1

#define chocColor vec3(0.27, 0.17, 0.11)// * 0.45  // uncomment if you prefer dark choc!


float hash(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i + vec2(0.0, 0.0)), hash(i + vec2(1.0, 0.0)), u.x),
               mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}

vec2 rotate(vec2 p, float a) {
    float s = sin(a); float c = cos(a);
    return vec2(p.x * c - p.y * s, p.x * s + p.y * c);
}

float getFractalHeight(vec2 uv) {
    float h = 0.0; float totalWeight = 0.0;
    float zoom = iTime * zoomSpeed; float rot = iTime * rotationSpeed;
    for(int i = 0; i < 9; i++) {
        float octave = mod(float(i) - zoom, 9.0);
        float freq = pow(1.8, octave);
        float amp = pow(0.5, octave * (1.8+0.25*sin(iTime*0.2)));
        float weight = 0.5 - 0.5 * cos(6.28318 * octave / 9.0);
        vec2 p = rotate(uv, rot * (float(i) * 0.1 + 1.0));        
        float n = 1.0 - abs(noise(p * freq + vec2(float(i) * 13.1)) * 2.0 - 1.0);
        h += n * n * amp * weight;
        totalWeight += amp * weight;
    }
    return h / totalWeight;
}

void mainImage( out vec4 fragColor, in vec2 fragCoord ){
    vec2 uv = (fragCoord.xy - 0.5 * iResolution.xy) / iResolution.y;
    float h = getFractalHeight(uv);
    
    // Normal Calculation
    // Vary the rounding of some of the sharp peaks over time
    float e = 0.012 + 0.005 * sin(iTime);
    float h_r = getFractalHeight(uv + vec2(e, 0.0));
    float h_u = getFractalHeight(uv + vec2(0.0, e));
    vec3 normal = normalize(vec3(h - h_r, h - h_u, e * 1.5));
    
    vec3 lightDir = normalize(vec3(-0.3, 0.3, 0.8));

    // Shadows
    float diff = dot(normal, lightDir);
    float hardShadow = smoothstep(0.1, 0.6, diff); 
    
    // Ambient Occlusion / Crevice Darkness
    float ao = pow(h, 2.0); 
    
    // Pushing contrast to desaturate shadows and highlights
    vec3 chocBase = mix(chocColor * 0.2, chocColor, hardShadow);
    chocBase = mix(chocBase, vec3(1.0), smoothstep(0.7, 1.2, diff*1.05));
    chocBase *= ao;

    fragColor = vec4(tanh(chocBase*5.), 1.0);
}
