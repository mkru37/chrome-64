#version 450

layout(location = 0) in vec2 inUv;

layout(set = 0, binding = 0) uniform SceneUniforms {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_pos;
    vec4 clip_params;
    vec4 sun_dir;
    vec4 fog_color;
    vec4 fog_params;
} ubo;

layout(set = 1, binding = 0) uniform sampler2D texColor;
layout(set = 1, binding = 1) uniform sampler2D texNormals;
layout(set = 1, binding = 2) uniform sampler2D texDepth;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 col = texture(texColor, inUv);
    vec4 nrm = texture(texNormals, inUv);
    float depth = texture(texDepth, inUv).r;
    float mode = ubo.clip_params.w;

    vec3 outRgb = col.rgb;
    if (mode > 0.5 && mode < 1.5) {
        outRgb = nrm.xyz * 0.5 + 0.5;
    } else if (mode >= 1.5 && mode < 2.5) {
        outRgb = vec3(depth);
    }
    outColor = vec4(outRgb, col.a);
}
