// Batched ZFUNC=EQUAL MaterialPayload (and merged Coat+Payload when GW_PAYLOAD_COAT) pass for GpuDrivenWorld (Tier 3 Option 3B).
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuWorldCommon.glsl"
#include "MaterialPayload.glsl"

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 4, std430) readonly buffer MaterialsBuf { GpuMaterialDesc materials[]; };

layout(push_constant) uniform Push {
    uvec4 params;
} pc;

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_smoothNormal;
layout(location = 2) in vec4 v_tangent;
layout(location = 3) in vec2 v_uv;
layout(location = 4) in vec4 v_color;
layout(location = 5) flat in uint v_instIdx;
layout(location = 6) in vec4 v_splat;

#ifdef GW_PAYLOAD_COAT
layout(location = 0) out vec4 o_coat;
layout(location = 1) out vec4 o_flake;
layout(location = 2) out vec4 o_payload;
#else
layout(location = 0) out vec4 o_payload;
#endif

vec4 sampleBindless(uint texSlot, uint smpIdx, vec2 uv, float bias) {
    if (smpIdx == 0u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[0]), uv, bias);
    if (smpIdx == 1u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[1]), uv, bias);
    if (smpIdx == 2u) return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[2]), uv, bias);
    return texture(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[3]), uv, bias);
}

vec4 sampleBindlessGrad(uint texSlot, uint smpIdx, vec2 uv, vec2 gx, vec2 gy) {
    if (smpIdx == 0u) return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[0]), uv, gx, gy);
    if (smpIdx == 1u) return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[1]), uv, gx, gy);
    if (smpIdx == 2u) return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[2]), uv, gx, gy);
    return textureGrad(sampler2D(u_textures[nonuniformEXT(texSlot)], u_samplers[3]), uv, gx, gy);
}

float ignNoise(vec2 vpos, float frameOff) {
    const vec2 p = vpos + vec2(frameOff);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

vec2 coatHash22(vec2 p) {
    vec3 p3 = fract(p.xyx * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

void main() {
    const GpuWorldInstance inst = instances[v_instIdx];
    const uint flags = inst.geom.w;
    const uint matCls = (flags >> 8u) & 0xFu;
    const bool isTerrainSplat = (matCls == 4u) && ((flags & GW_FLAG_SKINNED) == 0u);
    const bool isOuterGrass   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_GRASS) != 0u);
    const bool isOuterBush    = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_BUSH) != 0u);
    const bool isOuterWater   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_WATER) != 0u);
    const uint smpIdx = ((flags & GW_FLAG_CLAMP_U) != 0u ? 1u : 0u)
                      | ((flags & GW_FLAG_CLAMP_V) != 0u ? 2u : 0u);
    const float mipBias = f.texParams.x;

    // Match GpuWorld.frag fade-alpha and outer-ring horizon dither.
    const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
    const float fadeA = abs(inst.bmax.w);
    if (fadeA < 0.999) {
        const float ign = ignNoise(vpos, f.outerObjClip.z);
        const float n = (inst.bmax.w < 0.0) ? (1.0 - ign) : ign;
        if (fadeA <= 0.001 || n >= fadeA) discard;
    }
    if (f.camWorldPos.w > 0.5) {
        const float rDist = length(v_worldPos.xy);
        if (isTerrainSplat || isOuterWater) {
            if (f.outerTerClip.x > 0.0) {
                const float dOuter = (f.outerTerClip.x - rDist) * f.outerTerClip.y;
                if (dOuter <= 0.0) discard;
                if (dOuter < 1.0 && ignNoise(vpos, f.outerTerClip.z) >= dOuter) discard;
            }
        } else if (isOuterGrass) {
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

    if (isOuterWater) {
#ifdef GW_PAYLOAD_COAT
        o_coat  = vec4(0.0);
        o_flake = vec4(0.0);
#endif
        o_payload = EncodeMaterialPayload(0.0, 0.04, 1.0, 0.02);
        return;
    }

    if (isTerrainSplat) {
        vec4 w = max(v_splat, vec4(0.0));
        const float wSum = w.x + w.y + w.z + w.w;
        w = (wSum > 1.0e-5) ? (w / wSum) : vec4(1.0, 0.0, 0.0, 0.0);
        const uvec4 nSlots = floatBitsToUint(inst.matParams);
        const float terBias = mipBias - 1.0;
        float glossSum = 0.0;
        float nW = 0.0;
        for (int li = 0; li < 4; li++) {
            const float wi = w[li];
            const uint ns = nSlots[li];
            if (wi <= 0.004 || ns == 0u) continue;
            glossSum += sampleBindless(ns, 0u, v_uv, terBias).a * wi;
            nW += wi;
        }
        const float gloss = nW > 1.0e-5 ? (glossSum / nW) : 0.0;
        const float terRough = clamp((1.0 - gloss) * f.terrainData.y, 0.0, 1.0);
#ifdef GW_PAYLOAD_COAT
        o_coat  = vec4(0.0);
        o_flake = vec4(0.0);
#endif
        o_payload = EncodeMaterialPayload(0.0, terRough, 1.0, 0.04);
        return;
    }

    const bool alphaTest = (flags & GW_FLAG_ALPHA_TEST) != 0u;
    const vec4 diffSample = (inst.tex.x != 0u) ? sampleBindless(inst.tex.x, smpIdx, v_uv, mipBias) : vec4(1.0);
    if (alphaTest && inst.tex.x != 0u) {
        const bool hasVAlpha = inst.bmin.w < -1.0;
        const float alphaRefVal = hasVAlpha ? (-inst.bmin.w - 2.0) : inst.bmin.w;
        float cutAlpha = hasVAlpha ? (diffSample.a * v_color.a) : diffSample.a;
        if (cutAlpha < alphaRefVal) discard;
    }

    const vec4 normSample = (inst.tex.y != 0u) ? sampleBindless(inst.tex.y, smpIdx, v_uv, mipBias) : vec4(0.5, 0.5, 1.0, 0.0);
    const float gloss = normSample.a;

    const uint matIdx = (inst.matParams2.y > 0.5) ? uint(inst.matParams2.y + 0.5) : 0u;
    const GpuMaterialDesc mat = materials[matIdx];
    const uint matFlags = mat.meta.w;
    const uint rmaosSlot = mat.meta.x;
    const uint envMaskSlot = mat.meta.y;

    const bool hasSpec = (flags & GW_FLAG_SPECULAR) != 0u;
    const bool hasGlow = (flags & GW_FLAG_HAS_GLOW) != 0u;
    const bool hasVColor = (flags & GW_FLAG_HAS_VCOLOR) != 0u;
    const vec3 tint = hasVColor ? v_color.rgb : vec3(1.0);
    const vec3 albedoStored = clamp(diffSample.rgb * tint, vec3(0.0), vec3(1.0));

    const bool hasRmaos = (rmaosSlot != 0u);
    vec4 rmaos = vec4(1.0, 0.0, 1.0, 1.0);
    float rmaosAmb = 1.0;
    if (hasRmaos) {
        rmaos = sampleBindless(rmaosSlot, smpIdx, v_uv, mipBias);
        if ((matFlags & GW_MAT_HAS_RULE) != 0u && mat.pbr0.z <= 0.0) {
            if (rmaos.g > 0.10 && rmaos.g < 0.62 && mat.pbr0.x > 0.0)
                rmaos.r = max(rmaos.r, mat.pbr0.x * 0.85);
            rmaos.g *= smoothstep(0.58, 0.75, rmaos.g);
        }
        rmaosAmb = mix(1.0, rmaos.b, clamp(mat.pbr1.y, 0.0, 1.0));
    }

    const vec3 emitCol = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
    float glowDecouple = 0.0;
    if (hasGlow && inst.tex.z != 0u) {
        const vec3 glowRaw = sampleBindless(inst.tex.z, smpIdx, v_uv, mipBias).rgb * emitCol;
        const float glowScale = max(f.pbrEnv.x - 1.0e-4, 0.0);
        glowDecouple = (glowScale > 0.0) ? clamp(max(glowRaw.r, max(glowRaw.g, glowRaw.b)), 0.0, 1.0) : 0.0;
    }

    float rough = clamp(max(0.043, 1.0 - gloss) * f.misc2.y, 0.02, 1.0);
    const bool hasRoughRule = (mat.pbr0.x >= 0.0);
    if (hasRoughRule) {
        rough = clamp(mix(mat.pbr0.x, mat.pbr0.y, clamp(1.0 - gloss, 0.0, 1.0)), 0.02, 1.0);
    }

    float bridgeT = 0.0;
    float bridgeTMap = 0.0;
    float bridgeRough = rough;
    float bridgeF0 = 0.04;
    if (hasSpec && f.vanillaBridge.x > 0.0) {
        const float shine = clamp(abs(inst.matParams2.z), 2.0, 2048.0);
        const bool replaceAuthored = ((matFlags & GW_MAT_REPLACE_AUTHORED) != 0u) || (inst.matParams2.z < 0.0);
        const float a2 = 2.0 / (shine + 2.0);
        bridgeRough = clamp(max(sqrt(sqrt(a2)), 0.043) * f.misc2.y, 0.0, 1.0);
        bridgeF0 = min(4.0 * a2 * clamp(gloss, 0.0, 1.0), 1.0);
        const bool overMaps = f.vanillaBridge.y > 0.5;
        const float t = replaceAuthored ? 0.0 : clamp(gloss * 25.0, 0.0, 1.0) * f.vanillaBridge.x;
        bridgeTMap = (hasRmaos && overMaps) ? t : 0.0;
        bridgeT = (hasRmaos && !overMaps) ? 0.0 : t;
        if (!hasRmaos && bridgeT > 0.0) {
            if (f.vanillaBridge.z < 0.999) {
                const float bridgeRoughW = bridgeT * clamp(f.vanillaBridge.z / max(2.0 * a2, 1.0e-4), 0.0, 1.0);
                const float rSafe = hasRoughRule ? rough : max(rough, min(bridgeRough, 0.40));
                rough = clamp(mix(rSafe, bridgeRough, bridgeRoughW), 0.02, 1.0);
            } else {
                rough = clamp(mix(rough, bridgeRough, bridgeT), 0.02, 1.0);
            }
        }
    }

    const float deferredSheen = f.misc.w;
    if (!hasSpec && deferredSheen > 0.0) {
        rough = deferredSheen;
    }

    float metal = 0.0;
    const bool matUseEnvMap = (matFlags & GW_MAT_USE_ENV_MAP) != 0u;
    const int metalMode = int((matFlags >> 8u) & 0xFu);
    if (hasRmaos) {
        rough = max(rmaos.r, 0.02);
        if (bridgeTMap > 0.0) {
            rough = clamp(mix(rough, bridgeRough, bridgeTMap), 0.02, 1.0);
        }
        const bool metalFromMap = (matFlags & GW_MAT_RMAOS_METAL_MAP) != 0u;
        if (metalFromMap) {
            metal = clamp(rmaos.g, 0.0, 1.0);
        } else if (matUseEnvMap) {
            const float envMaskVal = (envMaskSlot != 0u)
                ? sampleBindless(envMaskSlot, smpIdx, v_uv, mipBias).r
                : mix(gloss, 1.0, mat.pbr1.x);
            metal = clamp(mat.pbr0.w * envMaskVal, 0.0, 1.0) * f.pbrEnv.w;
        } else if (metalMode == 3) {
            metal = clamp(mat.pbr0.z, 0.0, 1.0);
        } else if (metalMode == 2 && envMaskSlot != 0u) {
            metal = clamp(sampleBindless(envMaskSlot, smpIdx, v_uv, mipBias).r * mat.pbr0.z, 0.0, 1.0);
        } else if (metalMode == 1 || metalMode == 2 || metalMode == 4) {
            const float peak = max(max(albedoStored.r, albedoStored.g), albedoStored.b);
            const float chroma = (peak - min(min(albedoStored.r, albedoStored.g), albedoStored.b)) / max(peak, 0.001);
            const float greyness = 1.0 - smoothstep(f.pbrMetal.z, max(f.pbrMetal.w, f.pbrMetal.z + 0.001), chroma);
            const float maskMix = mix(f.pbrMetal.y, 1.0, smoothstep(0.05, 0.45, gloss));
            const float strength = (metalMode == 4) ? f.pbrEnv.w : mat.pbr0.z;
            metal = clamp(greyness * maskMix * strength, 0.0, 1.0);
        }
    } else if (matUseEnvMap) {
        const float envMaskVal = (envMaskSlot != 0u)
            ? sampleBindless(envMaskSlot, smpIdx, v_uv, mipBias).r
            : mix(gloss, 1.0, mat.pbr1.x);
        metal = clamp(mat.pbr0.w * envMaskVal, 0.0, 1.0) * f.pbrEnv.w;
        if (metal > 0.001) {
            float metalRough = clamp((mat.pbr0.x >= 0.0)
                ? mix(mat.pbr0.y, mat.pbr0.x, envMaskVal)
                : mix(f.pbrEnv.y, f.pbrEnv.z, envMaskVal), 0.02, 1.0);
            if (bridgeT > 0.0) {
                metalRough = mix(metalRough, min(metalRough, bridgeRough), bridgeT * envMaskVal);
            }
            rough = mix(rough, metalRough, metal);
        }
    } else {
        float metalMaskW = gloss;
        if (metalMode == 3) {
            metal = clamp(mat.pbr0.z, 0.0, 1.0);
        } else if (metalMode == 2 && envMaskSlot != 0u) {
            const float maskR = sampleBindless(envMaskSlot, smpIdx, v_uv, mipBias).r;
            metal = clamp(maskR * mat.pbr0.z, 0.0, 1.0);
            metalMaskW = maskR;
        } else if (metalMode == 1 || metalMode == 2 || metalMode == 4) {
            const float peak = max(max(albedoStored.r, albedoStored.g), albedoStored.b);
            const float chroma = (peak - min(min(albedoStored.r, albedoStored.g), albedoStored.b)) / max(peak, 0.001);
            const float greyness = 1.0 - smoothstep(f.pbrMetal.z, max(f.pbrMetal.w, f.pbrMetal.z + 0.001), chroma);
            const float maskMix = mix(f.pbrMetal.y, 1.0, smoothstep(0.05, 0.45, gloss));
            const float strength = (metalMode == 4) ? f.pbrEnv.w : mat.pbr0.z;
            metal = clamp(greyness * maskMix * strength, 0.0, 1.0);
        }
        if (metal > 0.001) {
            float metalRough = clamp((mat.pbr0.x >= 0.0)
                ? mix(mat.pbr0.y, mat.pbr0.x, metalMaskW)
                : mix(f.pbrEnv.y, f.pbrEnv.z, metalMaskW), 0.02, 1.0);
            if (bridgeT > 0.0) {
                metalRough = mix(metalRough, min(metalRough, bridgeRough), bridgeT * metalMaskW);
            }
            rough = mix(rough, metalRough, metal);
        }
    }

    if (hasGlow && glowDecouple > 0.0) {
        rough = mix(rough, 1.0, glowDecouple);
        metal *= (1.0 - glowDecouple);
    }

    const float plainF0 = hasRmaos ? (0.04 * rmaos.a) : 0.04;
    const float cappedBridgeF0 = min(bridgeF0, f.vanillaBridge.z);
    const float f0 = (hasRmaos || bridgeT > 0.001)
        ? clamp(max(mix(plainF0, cappedBridgeF0, bridgeT), 0.02) * (1.0 - glowDecouple), 0.0, kMatPayloadMaxF0)
        : clamp(0.04 * (1.0 - glowDecouple), 0.0, kMatPayloadMaxF0);

#ifdef GW_PAYLOAD_COAT
    const uint coatSlot = mat.meta.z;
    if (coatSlot != 0u) {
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
                if (d2 < bestD) { bestD = d2; bestId = id; bestRnd = rnd; }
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
    } else {
        o_coat  = vec4(0.0);
        o_flake = vec4(0.0);
    }
#endif

    o_payload = EncodeMaterialPayload(metal, rough, rmaosAmb, f0);
}
