// Batched ZFUNC=EQUAL coat/micro-flake pass for GPU-driven static world meshes (Tier 2).
// Writes VmCoat::CoatSurf (COLOR0) and VmCoat::FlakeSurf (COLOR1) matching VmCoat.h WritePS.
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuWorldCommon.glsl"

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 4, std430) readonly buffer MaterialsBuf { GpuMaterialDesc materials[]; };

layout(push_constant) uniform Push {
    uvec4 params; // x = passTag
} pc;

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_smoothNormal;
layout(location = 2) in vec4 v_tangent;
layout(location = 3) in vec2 v_uv;
layout(location = 4) in vec4 v_color;
layout(location = 5) flat in uint v_instIdx;
layout(location = 6) in vec4 v_splat;

layout(location = 0) out vec4 o_coat;
layout(location = 1) out vec4 o_flake;

vec4 sampleBindless(uint texSlot, uint smpIdx, vec2 uv, float bias) {
    if (smpIdx == 0u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[0]), uv, bias);
    if (smpIdx == 1u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[1]), uv, bias);
    if (smpIdx == 2u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[2]), uv, bias);
    return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[3]), uv, bias);
}

vec2 coatHash22(vec2 p) {
    vec3 p3 = fract(p.xyx * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

float ignNoise(vec2 vpos, float frameOff) {
    const vec2 p = vpos + vec2(frameOff);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
    const GpuWorldInstance inst = instances[v_instIdx];
    const uint flags = inst.geom.w;
    const uint matCls = (flags >> 8u) & 0xFu;
    const bool isTerrainSplat = (matCls == 4u) && ((flags & GW_FLAG_SKINNED) == 0u);
    const bool isOuterWater   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_WATER) != 0u);
    if (isTerrainSplat || isOuterWater) discard;

    const uint matIdx = (inst.matParams2.y > 0.5) ? uint(inst.matParams2.y + 0.5) : 0u;
    const GpuMaterialDesc mat = materials[matIdx];
    const uint coatSlot = mat.meta.z;
    if (coatSlot == 0u) discard;

    const uint smpIdx = ((flags & GW_FLAG_CLAMP_U) != 0u ? 1u : 0u)
                      | ((flags & GW_FLAG_CLAMP_V) != 0u ? 2u : 0u);
    const float mipBias = f.texParams.x;

    // Match GpuWorld.frag fade-alpha, outer-ring horizon dither, and alpha-test visibility.
    const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
    const float fadeA = abs(inst.bmax.w);
    if (fadeA < 0.999) {
        const float ign = ignNoise(vpos, f.outerObjClip.z);
        const float n = (inst.bmax.w < 0.0) ? (1.0 - ign) : ign;
        if (fadeA <= 0.001 || n >= fadeA) discard;
    }
    if (f.camWorldPos.w > 0.5) {
        const float rDist = length(v_worldPos.xy);
        const bool isOuterGrass = ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_GRASS) != 0u);
        const bool isOuterBush  = ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_BUSH) != 0u);
        if (isOuterGrass) {
            if (f.outerGrassFade.w <= 0.0) discard;
            if (f.outerGrassFade.y > f.outerGrassFade.x) {
                const float gIn  = clamp((rDist - f.outerGrassFade.x) / max(f.outerGrassFade.y - f.outerGrassFade.x, 1.0), 0.0, 1.0);
                const float gOut = (f.outerGrassFade.w > f.outerGrassFade.z)
                    ? clamp((f.outerGrassFade.w - rDist) / max(f.outerGrassFade.w - f.outerGrassFade.z, 1.0), 0.0, 1.0)
                    : 1.0;
                const float gCov = min(gIn, gOut);
                if (gCov <= 0.001) discard;
                if (gCov < 0.999 && ignNoise(vpos, f.outerObjClip.z) >= gCov) discard;
            }
        } else if (isOuterBush) {
            if (f.outerGrassFade.w <= 0.0) discard;
            if (f.outerGrassFade.w > f.outerGrassFade.z) {
                const float bOut = clamp((f.outerGrassFade.w - rDist) / max(f.outerGrassFade.w - f.outerGrassFade.z, 1.0), 0.0, 1.0);
                if (bOut <= 0.001) discard;
                if (bOut < 0.999 && ignNoise(vpos, f.outerObjClip.z) >= bOut) discard;
            }
        } else if (f.outerObjClip.x > 0.0) {
            const float dOuter = (f.outerObjClip.x - rDist) * f.outerObjClip.y;
            if (dOuter <= 0.0) discard;
            if (dOuter < 1.0 && ignNoise(vpos, f.outerObjClip.z) >= dOuter) discard;
        }
    }
    const bool alphaTest = (flags & GW_FLAG_ALPHA_TEST) != 0u;
    if (alphaTest && inst.tex.x != 0u) {
        const float alphaRefVal = (inst.bmin.w < -0.5) ? (-inst.bmin.w - 2.0) : inst.bmin.w;
        const bool hasVAlpha = (inst.bmin.w < -0.5);
        float cutAlpha = sampleBindless(inst.tex.x, smpIdx, v_uv, mipBias).a;
        if (hasVAlpha) cutAlpha *= v_color.a;
        if (cutAlpha < alphaRefVal) discard;
    }

    const vec4 c = sampleBindless(coatSlot, 0u, v_uv, mipBias);
    const vec2 duvdx = dFdx(v_uv);
    const vec2 duvdy = dFdy(v_uv);
    const float uvPix = max(length(duvdx), length(duvdy));

    const float p1Scale = 520.0;
    const float p2Scale = 1150.0;
    const float pTiltMax = 0.90;

    const vec2 p1 = v_uv * p1Scale;
    const vec2 ip1 = floor(p1);
    const vec2 fp1 = fract(p1);
    float bestD = 8.0;
    vec2 bestId = ip1;
    vec2 bestRnd = vec2(0.5);
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            const vec2 nb = vec2(float(dx), float(dy));
            const vec2 id = ip1 + nb;
            const vec2 rnd = coatHash22(id);
            const vec2 diff = nb + (0.14 + 0.72 * rnd) - fp1;
            const float d2 = dot(diff, diff);
            if (d2 < bestD) {
                bestD = d2;
                bestId = id;
                bestRnd = rnd;
            }
        }
    }
    const vec2 h1 = coatHash22(bestId + vec2(17.3, 53.7));
    const float ang1 = h1.x * 6.2831853;
    const float rad1 = pow(max(h1.y, 1.0e-4), 0.65);
    const float shape1 = smoothstep(0.32, 0.15, bestD);
    const float active1 = step(0.28, bestRnd.y);
    const float aa1 = 1.0 - smoothstep(0.85, 2.20, uvPix * p1Scale);
    const vec2 tilt1 = vec2(cos(ang1), sin(ang1)) * rad1;

    const vec2 id2 = floor(v_uv * p2Scale);
    const vec2 h2 = coatHash22(id2 + vec2(91.1, 29.4));
    const float ang2 = h2.x * 6.2831853;
    const float rad2 = sqrt(h2.y);
    const float active2 = step(0.42, h2.y);
    const float aa2 = 1.0 - smoothstep(0.75, 2.00, uvPix * p2Scale);
    const vec2 tilt2 = vec2(cos(ang2), sin(ang2)) * (rad2 * 0.85);

    const bool use1 = (shape1 * active1 * aa1) > 0.25;
    const vec2 tiltUV = use1 ? tilt1 : tilt2;
    const float tiltLen = length(tiltUV);
    const float flakeCov = use1 ? (shape1 * aa1) : (active2 * aa2 * 0.72);

    const float det = duvdx.x * duvdy.y - duvdy.x * duvdx.y;
    const float invDet = abs(det) > 1.0e-12 ? (1.0 / det) : 0.0;
    const vec2 w = vec2(duvdy.y * tiltUV.x - duvdy.x * tiltUV.y,
                       -duvdx.y * tiltUV.x + duvdx.x * tiltUV.y) * invDet;
    const float wLen = length(w);
    const vec2 wDir = wLen > 1.0e-6 ? (w / wLen) : vec2(0.0);
    const float tiltMag = clamp(tiltLen, 0.0, 1.0) * pTiltMax * ((c.g > 0.002 && flakeCov > 0.02) ? 1.0 : 0.0);
    const float seed = use1 ? bestRnd.x : h2.x;
    const float coatDist = min(length(v_worldPos), 65000.0);

    o_coat  = vec4(clamp(c.r, 0.0, 1.0), clamp(c.g * flakeCov, 0.0, 1.0), clamp(c.b, 0.0, 1.0), clamp(c.a, 0.0, 1.0));
    o_flake = vec4(wDir * tiltMag, coatDist, seed);
}
