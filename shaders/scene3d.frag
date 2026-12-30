#version 450

layout(location = 0) in vec3 inViewNormal;
layout(location = 1) in vec2 inUv0;
layout(location = 2) in vec2 inUv1;
layout(location = 3) in vec2 inUvLmap;
layout(location = 4) in vec3 inWorldNormal;
layout(location = 5) in vec3 inWorldPos;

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

layout(set = 1, binding = 0) uniform sampler2D texAlbedo;
layout(set = 1, binding = 1) uniform sampler2D texDetail;
layout(set = 1, binding = 2) uniform sampler2D texLightmap;

layout(push_constant) uniform DrawPushConstants {
    mat4 model;
    vec4 material_params; // x=packed flags, y=detail_mode, z=packed (bit0=is_terrain, bit1=tmu0_planar, bit2=detail_planar, bit3=dual_uv_scale), w=<0=>sky/unlit, >=0=>emissive
    vec4 state_params;    // x=alpha_op (0=None,1=G,2=GE,3=L,4=LE,5=Eq,6=NEq), y=alpha_ref, z=fog_mode (0=Normal,1=NoFog,2=BlackFog), w=<0=>opaque(a=1)
    vec4 tint_rgba;       // RGB+A tint (CMeshObject::meshColor[4] / FX q.colorRgba)
    vec4 uv_transform;    // xy=scroll_uv (or detail scale_uv in dual_uv_scale mode), z=scale_u, w=scale_v (TexMod, RE-039B)
} pc;

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outViewNormals;

void main() {
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1: planar = worldPos.xz)
    int mp0Int = int(pc.material_params.x + 0.5);
    int mp2Int = int(pc.material_params.z + 0.5);
    bool isTerrain = (mp2Int & 1) != 0;
    bool useTmu0Planar = (mp2Int & 2) != 0;
    bool useDetailPlanar = (mp2Int & 4) != 0;
    bool useDualUvScale = (mp2Int & 8) != 0;
    bool useDetailTexMod = (mp0Int & 256) != 0;

    vec2 planarUv = inWorldPos.xz;
    vec2 uv0Base = useTmu0Planar ? planarUv : inUv0;
    vec2 detailBaseNonDual = useDetailPlanar ? planarUv : (useDetailTexMod ? inUv0 : inUv1);
    vec2 detailBaseDual = useDetailPlanar ? planarUv : inUv1;

    vec2 uv0Eff = useDualUvScale
        ? (uv0Base * pc.uv_transform.zw)
        : (useDetailTexMod ? uv0Base : (uv0Base * pc.uv_transform.zw + pc.uv_transform.xy));
    vec2 detailUvEff = useDualUvScale
        ? (detailBaseDual * pc.uv_transform.xy)
        : (useDetailTexMod ? (detailBaseNonDual * pc.uv_transform.zw + pc.uv_transform.xy) : detailBaseNonDual);

    vec4 albedo = texture(texAlbedo, uv0Eff);
    float effA = albedo.a * pc.tint_rgba.a;

    // Alpha-Test (RE-008 / RE-039A #5): evaluate AFTER tint alpha modulation
    float aOp = pc.state_params.x;
    float aRef = pc.state_params.y;
    if (aOp > 0.5) {
        bool pass = true;
        if (aOp < 1.5) pass = (effA > aRef);
        else if (aOp < 2.5) pass = (effA >= aRef);
        else if (aOp < 3.5) pass = (effA < aRef);
        else if (aOp < 4.5) pass = (effA <= aRef);
        else if (aOp < 5.5) pass = (abs(effA - aRef) < 0.004);
        else pass = (abs(effA - aRef) >= 0.004);
        if (!pass) discard;
    }

    vec4 detail = texture(texDetail, detailUvEff);
    vec4 lmap = texture(texLightmap, inUvLmap);

    // TMU1 ColorOp: 5=AlphaSi, 4=AlphaSiNoise, 3=mul2x, 2=add, 1=mul (RE-039B / QA-083)
    // SRC: ChromeEngine2.c:295499-295545, Data/materials/Templates/Sterowka.psh:25-33, LightmapMask.psh:15-17
    bool isAlphaSiMode = (pc.material_params.y > 3.5);
    vec3 detailCombined = albedo.rgb;
    if (!isAlphaSiMode) {
        if (pc.material_params.y > 2.5) detailCombined = albedo.rgb * detail.rgb * 2.0;
        else if (pc.material_params.y > 1.5) detailCombined = albedo.rgb + detail.rgb;
        else if (pc.material_params.y > 0.5) detailCombined = albedo.rgb * detail.rgb;
    }
    vec3 baseRgb = detailCombined * pc.tint_rgba.rgb;

    vec3 wN = (dot(inWorldNormal, inWorldNormal) > 1e-8) ? normalize(inWorldNormal) : vec3(0.0, 1.0, 0.0);
    if (!gl_FrontFacing) wN = -wN;
    vec3 sunN = normalize(ubo.sun_dir.xyz);
    float ndotl = max(dot(wN, sunN), 0.0);
    float sunFactor = ubo.sun_dir.w + (1.0 - ubo.sun_dir.w) * ndotl;

    bool isSky = (pc.material_params.w < -0.5);
    bool useLmap = ((mp0Int & 1) != 0) || isTerrain;
    vec3 siMask = (pc.material_params.y > 4.5) ? vec3(albedo.a) : (detail.rgb * albedo.a);
    vec3 lmapEff = isAlphaSiMode ? (lmap.rgb + siMask) : lmap.rgb;
    vec3 litRgb = useLmap ? (baseRgb * lmapEff) : (baseRgb * sunFactor);
    float emissiveK = max(pc.material_params.w, 0.0);
    vec3 finalRgb = isSky ? baseRgb : (litRgb + baseRgb * emissiveK);

    // Fog: Linear (1), Exp (2), Exp2 (3) (RE-008 / RE-039A #7)
    float fogMode = pc.state_params.z;
    if (ubo.fog_color.w > 0.5 && (fogMode < 0.5 || fogMode > 1.5)) {
        float dist = length(inWorldPos - ubo.camera_pos.xyz);
        float fType = ubo.fog_params.z;
        float fogFactor;
        if (fType > 2.5) {
            float dd = ubo.fog_params.w * dist;
            fogFactor = clamp(1.0 - exp(-(dd * dd)), 0.0, 1.0);
        } else if (fType > 1.5) {
            fogFactor = clamp(1.0 - exp(-(ubo.fog_params.w * dist)), 0.0, 1.0);
        } else {
            float range = max(ubo.fog_params.y - ubo.fog_params.x, 1.0);
            fogFactor = clamp((dist - ubo.fog_params.x) / range, 0.0, 1.0);
        }
        vec3 targetFogColor = (fogMode > 1.5) ? vec3(0.0) : ubo.fog_color.rgb;
        finalRgb = mix(finalRgb, targetFogColor, fogFactor);
    }

    float finalA = (pc.state_params.w < -0.5) ? 1.0 : effA;
    outColor = vec4(finalRgb, finalA);

    vec3 vN = (dot(inViewNormal, inViewNormal) > 1e-8) ? normalize(inViewNormal) : vec3(0.0, 0.0, 1.0);
    if (!gl_FrontFacing) vN = -vN;
    float matFlag = isSky ? 0.0 : (isTerrain ? 1.0 : 2.0);
    outViewNormals = vec4(vN, matFlag);
}
