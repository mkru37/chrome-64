#version 450
// SRC: Data/materials/sprites/mask.mat:16-42 (TMU0: mul color+alpha; TMU1: color=current, alpha=mul)
// Reference GLSL matching scripts/build_shaders_spv.py :: build_hud2d_frag()

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec2 inMaskUv;

layout(set = 0, binding = 0) uniform sampler2D texSprite;
layout(set = 0, binding = 1) uniform sampler2D texMask;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 tex = texture(texSprite, inUv);
    vec4 mask = texture(texMask, inMaskUv);
    vec4 base = tex * inColor;
    outColor = vec4(base.rgb, base.a * mask.a);
}
