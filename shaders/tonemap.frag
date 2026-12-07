#version 450
layout(set = 0, binding = 0) uniform sampler2D uHdr;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
// ACES filmic (Narkowicz fit). Output is linear; the sRGB target applies the OETF.
vec3 aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }
void main() { outColor = vec4(aces(texture(uHdr, vUV).rgb), 1.0); }
