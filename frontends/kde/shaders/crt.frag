#version 440

// The glass of the AppleColor RGB Monitor: apple2crt_shade() in
// core/src/crt.c, which has the explanations, must stay the same as this.
// tex is apple2crt_beam()'s picture, sampled linearly.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform Params {
    vec4 rect;
    vec4 spot;    // lines, k, gain, mask
    vec4 triads;  // periods across, down
};
layout(binding = 1) uniform sampler2D tex;

vec3 toLinear(vec3 v)
{
    return mix(v / 12.92, pow((v + 0.055) / 1.055, vec3(2.4)), step(0.04045, v));
}

vec3 toSrgb(vec3 l)
{
    return mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, l));
}

void main()
{
    float line = vUv.y * spot.x;
    float first = floor(line - 0.5) - 1.0;
    vec3 l = vec3(0.0);
    for (int i = 0; i < 4; i++) {
        float centre = first + float(i) + 0.5;
        float d = centre - line;
        l += toLinear(texture(tex, vec2(vUv.x, centre / spot.x)).rgb) * exp(spot.y * d * d);
    }
    l *= spot.z;

    vec3 a = 6.2831853 * (vUv.x * triads.x + vec3(0.0, 1.0, 2.0) / 3.0);
    float b = 6.2831853 * vUv.y * triads.y * 0.8660254;
    vec3 m = (cos(a) + 2.0 * cos(a / 2.0) * cos(b)) / 1.5;
    vec3 amp = clamp((1.0 - l) / max(2.0 * l, 1e-6), 0.0, spot.w);
    fragColor = vec4(toSrgb(clamp(l * (1.0 + amp * m), 0.0, 1.0)), 1.0);
}
