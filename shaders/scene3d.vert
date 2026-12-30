#version 450

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv0;
layout(location = 3) in vec2 inUv1;
layout(location = 4) in vec2 inUvLmap;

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

layout(push_constant) uniform DrawPushConstants {
    mat4 model;
    vec4 material_params; // x=use_lightmap, y=use_detail, z=is_terrain, w=is_sky (<0 => sky)
    vec4 state_params;    // x=alpha_op, y=alpha_ref, z=fog_mode, w=reserved
} pc;

layout(location = 0) out vec3 outViewNormal;
layout(location = 1) out vec2 outUv0;
layout(location = 2) out vec2 outUv1;
layout(location = 3) out vec2 outUvLmap;
layout(location = 4) out vec3 outWorldNormal;
layout(location = 5) out vec3 outWorldPos;

void main() {
    vec4 worldPos = pc.model * vec4(inPos, 1.0);
    gl_Position = ubo.view_proj * worldPos;

    vec3 worldN = (pc.model * vec4(inNormal, 0.0)).xyz;
    float wLen2 = dot(worldN, worldN);
    worldN = (wLen2 > 1e-8) ? normalize(worldN) : vec3(0.0, 1.0, 0.0);

    vec3 viewN = (ubo.view * vec4(worldN, 0.0)).xyz;
    float vLen2 = dot(viewN, viewN);
    viewN = (vLen2 > 1e-8) ? normalize(viewN) : vec3(0.0, 0.0, 1.0);

    outViewNormal = viewN;
    outUv0 = inUv0;
    outUv1 = inUv1;
    outUvLmap = inUvLmap;
    outWorldNormal = worldN;
    outWorldPos = worldPos.xyz;
}
