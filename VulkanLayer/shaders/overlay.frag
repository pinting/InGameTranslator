#version 450

layout(set = 0, binding = 0) uniform sampler2D fontAtlas;

layout(push_constant) uniform PushConstants {
    vec2 screenSize;
    uint isSrgb;
    uint pad;
} pc;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;

layout(location = 0) out vec4 outColor;

vec3 srgbToLinear(vec3 c) {
    bvec3 cutoff = lessThanEqual(c, vec3(0.04045));
    vec3 lower = c / 12.92;
    vec3 higher = pow((c + vec3(0.055)) / vec3(1.055), vec3(2.4));
    return mix(higher, lower, cutoff);
}

void main() {
    float coverage = texture(fontAtlas, inUv).r;
    float alpha = inColor.a * coverage;
    if (alpha <= 0.001) {
        discard;
    }
    vec3 rgb = (pc.isSrgb != 0u) ? srgbToLinear(inColor.rgb) : inColor.rgb;
    outColor = vec4(rgb, alpha);
}
