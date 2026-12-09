// Bindless GBufferV2 + ambient/emissive/fog writer for GPU-driven static world meshes (1.9-gpuworld).
// Build: glslangValidator -V --target-env vulkan1.2 -o GpuWorld.frag.spv GpuWorld.frag
#version 450
#extension GL_GOOGLE_include_directive : enable
#extension GL_EXT_nonuniform_qualifier : require
#include "GpuWorldCommon.glsl"
#ifdef GPU_WORLD_OPAQUE
layout(early_fragment_tests) in;
#endif

layout(set = 0, binding = 0) uniform sampler u_samplers[4];
layout(set = 0, binding = 1) uniform texture2D u_textures[];

layout(set = 1, binding = 0, std430) readonly buffer FrameBuf     { GpuWorldFrame f; };
layout(set = 1, binding = 1, std430) readonly buffer InstancesBuf { GpuWorldInstance instances[]; };
layout(set = 1, binding = 4, std430) readonly buffer MaterialsBuf { GpuMaterialDesc materials[]; };

layout(push_constant) uniform Push {
    uvec4 params; // x = passTag (1 = Pass1, 2 = Pass2)
} pc;

layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_smoothNormal;
layout(location = 2) in vec4 v_tangent;
layout(location = 3) in vec2 v_uv;
layout(location = 4) in vec4 v_color;
layout(location = 5) flat in uint v_instIdx;
layout(location = 6) in vec4 v_splat;

layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_albedo;
layout(location = 2) out vec4 o_material;
layout(location = 3) out vec4 o_normal;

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

float dustHash(vec2 p) {
    vec3 p3 = fract(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float dustNoise(vec2 p) {
    const vec2 i = floor(p);
    const vec2 f = fract(p);
    const vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(dustHash(i), dustHash(i + vec2(1.0, 0.0)), u.x),
               mix(dustHash(i + vec2(0.0, 1.0)), dustHash(i + vec2(1.0)), u.x), u.y);
}

vec3 dustCover(vec3 albedo, vec3 worldN, vec3 camRelPos) {
    if (f.dustData.x <= 0.0 || worldN.z <= f.dustData.z) return albedo;
    const float up = smoothstep(f.dustData.z, f.dustData.w, worldN.z);
    float patches = 1.0;
    if (f.dustColor.w > 0.0) {
        const vec2 w = (camRelPos.xy + f.dustOrigin.xy) * f.dustData.y;
        float noise = dustNoise(w) * 0.7 + dustNoise(w * 4.3 + 11.7) * 0.3;
        if (f.dustOrigin.w > 0.0)
            noise *= mix(1.0, mix(0.3, 1.5, dustNoise(w * 0.19 + 5.3)), f.dustOrigin.w);
        patches = mix(1.0, clamp(noise * 2.4 - 0.7, 0.0, 1.0), f.dustColor.w);
    }
    const float cover = clamp(up * patches * f.dustData.x, 0.0, 1.0);
    const float aLum = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    const float dLum = max(dot(f.dustColor.rgb, vec3(0.2126, 0.7152, 0.0722)), 1.0e-3);
    const float detail = aLum / dLum;
    return mix(albedo, f.dustColor.rgb * mix(1.0, clamp(detail, 0.25, 2.0), 0.33), cover);
}

vec2 terVarHash(vec2 s) {
    s = fract(s * vec2(1271.5151, 3337.8237));
    s += dot(s, s.yx + 19.19);
    return fract((s.xx + s.yy) * s.yx);
}

struct TerVarOffsets {
    vec2 off1;
    vec2 off2;
    float tap1W;
};

TerVarOffsets computeTerVarOffsets(vec2 uv, float scale) {
    const vec2 uvs = uv * scale;
    const vec2 skewUV = vec2(uvs.x - 0.57735027 * uvs.y, 1.15470054 * uvs.y);
    const vec2 vxID = floor(skewUV);
    const vec2 fr = fract(skewUV);
    const float bz = 1.0 - fr.x - fr.y;
    vec3 c0, c1, c2;
    if (bz > 0.0) {
        c0 = vec3(vxID, bz);
        c1 = vec3(vxID + vec2(0.0, 1.0), fr.y);
        c2 = vec3(vxID + vec2(1.0, 0.0), fr.x);
    } else {
        c0 = vec3(vxID + 1.0, -bz);
        c1 = vec3(vxID + vec2(1.0, 0.0), 1.0 - fr.y);
        c2 = vec3(vxID + vec2(0.0, 1.0), 1.0 - fr.x);
    }
    vec3 tmp;
    if (c1.z > c0.z) { tmp = c0; c0 = c1; c1 = tmp; }
    if (c2.z > c0.z) { tmp = c0; c0 = c2; c2 = tmp; }
    if (c2.z > c1.z) { tmp = c1; c1 = c2; c2 = tmp; }
    float w1 = clamp(c0.z, 0.0, 1.0);
    w1 *= w1;
    float w2 = clamp(c1.z, 0.0, 1.0);
    w2 *= w2;
    const float rankFade = smoothstep(0.0, 0.1, c1.z - c2.z);
    const float domGuard = smoothstep(0.0, 0.02, c0.z - c1.z);
    w2 *= mix(1.0, rankFade, domGuard);
    TerVarOffsets o;
    o.off1 = terVarHash(c0.xy);
    o.off2 = terVarHash(c1.xy);
    o.tap1W = w1 / max(w1 + w2, 1.0e-8);
    return o;
}

float terVarWeight(vec4 s1, vec4 s2, float tap1W) {
    const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);
    const float h1 = mix(dot(s1.rgb, kLuma), s1.a, step(0.001, s1.a));
    const float h2 = mix(dot(s2.rgb, kLuma), s2.a, step(0.001, s2.a));
    const float inf = f.terrainVarData.y;
    const float w1 = tap1W * (1.0 + inf * h1);
    const float w2 = (1.0 - tap1W) * (1.0 + inf * h2);
    return w1 / max(w1 + w2, 1.0e-8);
}

vec2 objectLiteParallax(float viewDist, vec2 uv0, vec2 gx, vec2 gy, vec3 eyeTS, uint hSlot, uint smpIdx) {
    const float farness = clamp(viewDist / 2048.0, 0.0, 1.0);
    if (farness >= 1.0) return uv0;
    const float strength = (1.0 - farness * farness) * (1.0 - smoothstep(0.75, 1.0, farness));
    eyeTS = normalize(eyeTS);
    const float fullDepth = 0.1 * f.parallaxData.x;
    const float L = sqrt(min(dot(gx, gx), dot(gy, gy)));
    const float spanUV = length(eyeTS.xy) * fullDepth * strength;
    if (spanUV < 1.25 * L) return uv0;
    const float halfDepth = fullDepth * 0.5;
    int stepsLeft = int((8.0 * (1.0 - farness)) + 0.5);
    stepsLeft = clamp(((stepsLeft + 3) / 4) * 4, 4, 8);
    if (spanUV < 6.0 * L) stepsLeft = 4;
    const float layerH = 1.0 / float(stepsLeft);
    const vec2 uvPerLayer = eyeTS.xy * fullDepth * layerH;
    vec2 lastUV = eyeTS.xy * halfDepth + uv0;
    float lastRay = 1.0;
    float lastSurf = 1.0;
    vec2 ptHit = vec2(0.0);
    vec2 ptPrev = vec2(0.0);
    bool hit = false;
    while (stepsLeft > 0 && !hit) {
        const vec2 uv1 = lastUV - uvPerLayer;
        const vec2 uv2 = lastUV - 2.0 * uvPerLayer;
        const vec2 uv3 = lastUV - 3.0 * uvPerLayer;
        const vec2 uv4 = lastUV - 4.0 * uvPerLayer;
        const vec4 rayAt = vec4(lastRay) - vec4(1.0, 2.0, 3.0, 4.0) * layerH;
        const vec4 surfAt = vec4(
            sampleBindlessGrad(hSlot, smpIdx, uv1, gx, gy).r,
            sampleBindlessGrad(hSlot, smpIdx, uv2, gx, gy).r,
            sampleBindlessGrad(hSlot, smpIdx, uv3, gx, gy).r,
            sampleBindlessGrad(hSlot, smpIdx, uv4, gx, gy).r);
        const bvec4 hits = greaterThanEqual(surfAt, rayAt);
        if (any(hits)) {
            if (hits.w) { ptHit = vec2(rayAt.w, surfAt.w); ptPrev = vec2(rayAt.z, surfAt.z); }
            if (hits.z) { ptHit = vec2(rayAt.z, surfAt.z); ptPrev = vec2(rayAt.y, surfAt.y); }
            if (hits.y) { ptHit = vec2(rayAt.y, surfAt.y); ptPrev = vec2(rayAt.x, surfAt.x); }
            if (hits.x) { ptHit = vec2(rayAt.x, surfAt.x); ptPrev = vec2(lastRay, lastSurf); }
            hit = true;
        } else {
            lastUV = uv4;
            lastRay = rayAt.w;
            lastSurf = surfAt.w;
            stepsLeft -= 4;
        }
    }
    if (hit) {
        const float gapA = ptPrev.x - ptPrev.y;
        const float gapB = ptHit.x - ptHit.y;
        const float gapSpan = gapA - gapB;
        const float xing = (gapSpan == 0.0) ? ptHit.x : (ptHit.x * gapA - ptPrev.x * gapB) / gapSpan;
        const float xingSurf = sampleBindlessGrad(hSlot, smpIdx, eyeTS.xy * ((1.0 - xing) * -fullDepth + halfDepth) + uv0, gx, gy).r;
        if (xingSurf >= xing) ptHit = vec2(xing, xingSurf);
        else ptPrev = vec2(xing, xingSurf);
    }
    const float gapAbove = ptPrev.x - ptPrev.y;
    const float gapBelow = ptHit.x - ptHit.y;
    const float span = gapAbove - gapBelow;
    const float depthT = (span == 0.0) ? 0.0 : (ptHit.x * gapAbove - ptPrev.x * gapBelow) / span;
    const float shift = (1.0 - depthT) * -fullDepth + halfDepth;
    return mix(uv0, eyeTS.xy * shift + uv0, strength);
}

vec2 encodeNormal(vec3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-6);
    vec2 e = n.xy;
    if (n.z < 0.0) e = (1.0 - abs(e.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

float triangleFlip(vec3 n, vec3 p, vec3 face) {
    const float ff = dot(face, face);
    const float side = dot(face, p);
    const float nf = dot(n, face);
    const bool usable = side * side > 1.0e-8 * ff * dot(p, p);
    const float test = usable ? (nf * nf > 0.01 * dot(n, n) * ff ? nf * side : -1.0) : dot(n, p);
    return test > 0.0 ? -1.0 : 1.0;
}

vec3 skyAmbientRadiance(vec3 N) {
    vec3 E = f.skySH[0].rgb
           + f.skySH[1].rgb * N.y
           + f.skySH[2].rgb * N.z
           + f.skySH[3].rgb * N.x
           + f.skySH[4].rgb * (N.x * N.y)
           + f.skySH[5].rgb * (N.y * N.z)
           + f.skySH[6].rgb * (3.0 * N.z * N.z - 1.0)
           + f.skySH[7].rgb * (N.x * N.z)
           + f.skySH[8].rgb * (N.x * N.x - N.y * N.y);
    return sqrt(max(E, vec3(0.0)));
}

vec3 skyTerrainRadiance(vec3 N) {
    vec3 E = f.terrainSkySH[0].rgb
           + f.terrainSkySH[1].rgb * N.y
           + f.terrainSkySH[2].rgb * N.z
           + f.terrainSkySH[3].rgb * N.x
           + f.terrainSkySH[4].rgb * (N.x * N.y)
           + f.terrainSkySH[5].rgb * (N.y * N.z)
           + f.terrainSkySH[6].rgb * (3.0 * N.z * N.z - 1.0)
           + f.terrainSkySH[7].rgb * (N.x * N.z)
           + f.terrainSkySH[8].rgb * (N.x * N.x - N.y * N.y);
    return sqrt(max(E, vec3(0.0)));
}

float macroHash(vec2 p) {
    vec3 p3 = fract(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float macroNoise(vec2 p) {
    const vec2 i = floor(p);
    const vec2 g = fract(p);
    const vec2 u = g * g * (3.0 - 2.0 * g);
    return mix(mix(macroHash(i), macroHash(i + vec2(1.0, 0.0)), u.x),
               mix(macroHash(i + vec2(0.0, 1.0)), macroHash(i + vec2(1.0)), u.x), u.y);
}

vec3 macroVary(vec3 color, vec2 worldXY) {
    if (f.terrainMacro.x <= 0.0) return color;
    const vec2 w = worldXY * f.terrainMacro.y;
    const float brightness = clamp(((macroNoise(w) * 0.65 + macroNoise(w * 3.7 + 17.3) * 0.35) - 0.5) * 3.0, -1.0, 1.0);
    const float tint = clamp((macroNoise(w * 0.37 + 5.1) - 0.5) * 2.5, -1.0, 1.0);
    if (f.terrainMacro.x > 1.5) return vec3(0.25 + 0.2 * brightness);
    const vec3 varied = color * exp2(brightness * f.terrainMacro.z + tint * f.terrainMacro.w * vec3(0.6, 0.05, -0.6));
    return mix(color, max(varied, vec3(0.0)), clamp(f.terrainMacro.x, 0.0, 1.0));
}

float ignNoise(vec2 vpos, float frameOff) {
    const vec2 p = vpos + vec2(frameOff);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
    const vec3 dp1 = dFdx(v_worldPos);
    const vec3 dp2 = dFdy(v_worldPos);
    const vec2 duv1 = dFdx(v_uv);
    const vec2 duv2 = dFdy(v_uv);
    const float mipBias = f.texParams.x;

    const GpuWorldInstance inst = instances[v_instIdx];
    const uint flags = inst.geom.w;

    const bool twoSided    = (flags & GW_FLAG_TWO_SIDED) != 0u;
    const bool alphaTest   = (flags & GW_FLAG_ALPHA_TEST) != 0u;
    const bool hasSpec     = (flags & GW_FLAG_SPECULAR) != 0u;
    const bool hasSun      = (flags & GW_FLAG_HAS_SUN) != 0u;
    const bool clampU      = (flags & GW_FLAG_CLAMP_U) != 0u;
    const bool clampV      = (flags & GW_FLAG_CLAMP_V) != 0u;
    const bool noHighlight = (flags & GW_FLAG_NO_HIGHLIGHT) != 0u;
    const bool hasVColor   = (flags & GW_FLAG_HAS_VCOLOR) != 0u;
    const bool isExterior  = (flags & GW_FLAG_IS_EXTERIOR) != 0u;
    const bool isEnvMapped    = (flags & GW_FLAG_ENV_MAPPED) != 0u;
    const bool hasGlow        = (flags & GW_FLAG_HAS_GLOW) != 0u;
    const uint matCls         = (flags >> 8u) & 0xFu;
    const bool isTerrainSplat = (matCls == 4u) && ((flags & GW_FLAG_SKINNED) == 0u);
    const bool isOuterGrass   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_GRASS) != 0u);
    const bool isOuterBush    = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_BUSH) != 0u);
    const bool isOuterWater   = (f.camWorldPos.w > 0.5) && ((flags & GW_FLAG_SKINNED) == 0u) && ((flags & GW_FLAG_OUTER_WATER) != 0u);
    const uint smpIdx         = (clampU ? 1u : 0u) | (clampV ? 2u : 0u);

#ifndef GPU_WORLD_OPAQUE
    {
        const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
        // 1. Per-instance fade alpha:
        //    > 0 (near BSFadeNode fade-in): keep where ign < absFade
        //    < 0 (handing-off OuterRingLod cell): keep where (1.0 - ign) < absFade (strictly complementary)
        const float absFade = abs(inst.bmax.w);
        if (absFade < 0.999) {
            const float ign = ignNoise(vpos, f.outerObjClip.z);
            const float n = (inst.bmax.w < 0.0) ? (1.0 - ign) : ign;
            if (absFade <= 0.001 || n >= absFade)
                discard;
        }
        // 2. Outer-ring circular horizon complementary IGN dither (zero seam with xLODGen / TerrainLODTemplate)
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
            } else {
                if (f.outerObjClip.x > 0.0) {
                    const float dOuter = (f.outerObjClip.x - rDist) * f.outerObjClip.y;
                    if (dOuter <= 0.0) discard;
                    if (dOuter < 1.0 && ignNoise(vpos, f.outerObjClip.z) >= dOuter) discard;
                }
            }
        }
    }
#endif

    if (isOuterWater) {
        const float dist = length(v_worldPos);
        const vec3 V = normalize(-v_worldPos);
        const vec2 wXY = v_worldPos.xy + f.camWorldPos.xy;
        const float t = f.texParams.z;
        vec2 waveXY = vec2(0.0);
        if (inst.tex.y != 0u) {
            const vec3 n1 = sampleBindless(inst.tex.y, 0u, wXY * 0.0018 + vec2( 0.014,  0.029) * t, mipBias).xyz * 2.0 - 1.0;
            const vec3 n2 = sampleBindless(inst.tex.y, 0u, wXY * 0.0041 + vec2(-0.026, -0.017) * t, mipBias).xyz * 2.0 - 1.0;
            waveXY = (n1.xy * 0.65 + n2.xy * 0.35);
        }
        const float waveAmp = mix(0.30, 0.10, smoothstep(6000.0, 36000.0, dist));
        const vec3 smoothN = vec3(0.0, 0.0, 1.0);
        const vec3 shadeN  = normalize(vec3(waveXY * waveAmp, 1.0));

        const float gamma = f.ambientColor.w;
        const float invGamma = f.fogParams.w;
        const vec3 deepRaw = vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
        const bool hasShallow = (v_color.r < 0.99 || v_color.g < 0.99 || v_color.b < 0.99);
        const vec3 shallowRaw = hasShallow ? v_color.rgb : clamp(deepRaw * 1.8, vec3(0.0), vec3(1.0));
        const vec3 shallowLin = (gamma > 1.0) ? pow(max(shallowRaw, vec3(0.0)), vec3(gamma)) : shallowRaw;
        const vec3 deepLin    = (gamma > 1.0) ? pow(max(deepRaw,    vec3(0.0)), vec3(gamma)) : deepRaw;
        const vec3 waterBody  = mix(shallowLin, deepLin, smoothstep(0.0, 0.85, clamp(v_color.a, 0.0, 1.0)));

        const float NdotV = clamp(dot(shadeN, V), 0.0, 1.0);
        const float reflScale = clamp(f.texParams.w, 0.25, 1.25);
        const float fresnel = clamp((0.02 + 0.98 * pow(1.0 - NdotV, 5.0)) * reflScale, 0.02, 0.95);
        vec3 R = reflect(-V, shadeN);
        R.z = max(R.z, 0.03);
        R = normalize(R);
        vec3 skyRefl = skyAmbientRadiance(R);
        if (gamma > 1.0) skyRefl = pow(max(skyRefl, vec3(0.0)), vec3(gamma));
        vec3 skyUp = skyAmbientRadiance(smoothN);
        if (gamma > 1.0) skyUp = pow(max(skyUp, vec3(0.0)), vec3(gamma));
        const vec3 amb = f.ambientColor.rgb * f.misc2.x + ((isExterior && f.sunDir.w > 0.0) ? skyUp * f.sunDir.w : vec3(0.0));
        vec3 lighting = mix(waterBody * amb, skyRefl * 1.15, fresnel);
        const vec3 Lsun = normalize(f.sunDir.xyz);
        if (Lsun.z > 0.02) {
            const vec3 Hsun = normalize(Lsun + V);
            const float sunGlint = pow(max(dot(shadeN, Hsun), 0.0), 192.0) * smoothstep(0.02, 0.15, Lsun.z) * (0.45 * reflScale);
            lighting += max(skyRefl, vec3(0.35)) * sunGlint;
        }

        vec3 shaded = (gamma > 1.0) ? pow(max(lighting, vec3(0.0)), vec3(invGamma)) : lighting;
        float fogKeep = 1.0;
        if (f.fogColor.w > 0.5) {
            const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
            const float fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
            shaded = mix(shaded, f.fogColor.rgb, fogAmt);
            fogKeep = 1.0 - fogAmt;
        }
        const int dbg = int(f.misc.y + 0.5);
        if (dbg == 1) shaded = vec3(0.15, 0.85, 0.95);
        else if (dbg == 2) shaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);

        const vec3 outColor = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(shaded, vec3(0.0)), vec3(gamma)) : shaded;
        const vec2 shadeOct  = encodeNormal(shadeN);
        const vec2 smoothOct = encodeNormal(smoothN);
        const float waterRough = mix(0.055, 0.14, smoothstep(6000.0, 36000.0, dist));

        o_color    = vec4(outColor, 1.0);
        o_albedo   = vec4(waterBody * (1.0 - fresnel), 1.0);
        o_material = vec4(1.0 + 16.0, shadeOct.x, waterRough, shadeOct.y);
        o_normal   = vec4(smoothOct.x, smoothOct.y, min(dist, 65000.0), 1.0 + (48.0 * 3.0) / 1024.0);
        return;
    }

    vec4 diffSample = vec4(1.0);
    vec4 normSample = vec4(0.5, 0.5, 1.0, 0.0);
    bool hasNormTex = false;

    // Compute triangle-flipped smooth normal up front (used by Parallax tangent frame, ObjectDust, and GBuffer)
    const vec3 faceN = cross(dp1, dp2);
    const float lenN2 = dot(v_smoothNormal, v_smoothNormal);
    vec3 smoothN = lenN2 >= 1.0e-6 ? (v_smoothNormal * inversesqrt(lenN2)) : normalize(faceN * (dot(faceN, v_worldPos) > 0.0 ? -1.0 : 1.0));
    if (lenN2 >= 1.0e-6) {
        smoothN *= triangleFlip(smoothN, v_worldPos, faceN);
    }

    const bool isParallax = !isTerrainSplat && ((flags & (GW_FLAG_SKINNED | GW_FLAG_PLANT_WIND)) == 0u) &&
                            ((flags & GW_FLAG_PARALLAX) != 0u) && (inst.tex.w != 0u) && (f.parallaxData.x > 0.0);
    vec2 objUV = v_uv;
    const float objGradScale = exp2(mipBias);
    const vec2 objGx = duv1 * objGradScale;
    const vec2 objGy = duv2 * objGradScale;

    if (isTerrainSplat) {
        vec4 w = max(v_splat, vec4(0.0));
        const float wSum = w.x + w.y + w.z + w.w;
        w = (wSum > 1.0e-5) ? (w / wSum) : vec4(1.0, 0.0, 0.0, 0.0);
        const uvec4 dSlots = inst.tex;
        const uvec4 nSlots = floatBitsToUint(inst.matParams);

        const float terBias = mipBias - 1.0;
        const float terScale = exp2(terBias);
        const vec2 tgx = duv1 * terScale;
        const vec2 tgy = duv2 * terScale;
        const float varDist = length(v_worldPos);
        const float varBlend = (f.terrainVarData.x > 0.0)
            ? clamp((varDist - f.terrainVarData.z) / max(f.terrainVarData.w, 1.0), 0.0, 1.0)
            : 0.0;
        TerVarOffsets so;
        if (varBlend > 0.01) so = computeTerVarOffsets(v_uv, f.terrainVarData.x);

        vec3 dAccum = vec3(0.0);
        vec4 nAccum = vec4(0.0);
        float dW = 0.0;
        float nW = 0.0;
        for (int li = 0; li < 4; li++) {
            const float wi = w[li];
            const uint ds = dSlots[li];
            if (wi <= 0.004 || ds == 0u) continue;
            const uint ns = nSlots[li];
            vec3 dc;
            float sw = 1.0;
            if (varBlend > 0.01) {
                const vec4 s1 = sampleBindlessGrad(ds, 0u, v_uv + so.off1, tgx, tgy);
                const vec4 s2 = sampleBindlessGrad(ds, 0u, v_uv + so.off2, tgx, tgy);
                sw = terVarWeight(s1, s2, so.tap1W);
                const vec3 dStoch = mix(s2.rgb, s1.rgb, sw);
                dc = (varBlend < 0.99) ? mix(sampleBindless(ds, 0u, v_uv, terBias).rgb, dStoch, varBlend) : dStoch;
            } else {
                dc = sampleBindless(ds, 0u, v_uv, terBias).rgb;
            }
            dAccum += dc * wi;
            dW += wi;
            if (ns != 0u) {
                vec4 nc;
                if (f.terrainVarExtra.x > 0.5 && varBlend > 0.01) {
                    const vec4 n1 = sampleBindlessGrad(ns, 0u, v_uv + so.off1, tgx, tgy);
                    const vec4 n2 = sampleBindlessGrad(ns, 0u, v_uv + so.off2, tgx, tgy);
                    const vec4 nStoch = mix(n2, n1, sw);
                    nc = (varBlend < 0.99) ? mix(sampleBindless(ns, 0u, v_uv, terBias), nStoch, varBlend) : nStoch;
                } else {
                    nc = sampleBindless(ns, 0u, v_uv, terBias);
                }
                nAccum += nc * wi;
                nW += wi;
            }
        }
        diffSample = vec4(dW > 1.0e-5 ? (dAccum / dW) : vec3(0.45, 0.39, 0.31), 1.0);
        if (nW > 1.0e-5) {
            normSample = nAccum / nW;
            hasNormTex = true;
        }
    } else {
        if (isParallax) {
            const vec3 dp2perp = cross(dp2, smoothN);
            const vec3 dp1perp = cross(smoothN, dp1);
            const vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
            const vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
            const float invmax = inversesqrt(max(max(dot(t, t), dot(b, b)), 1.0e-30));
            const vec3 eyeW = normalize(-v_worldPos);
            const vec3 eyeTS = vec3(-dot(eyeW, t) * invmax, -dot(eyeW, b) * invmax, dot(eyeW, smoothN));
            if (eyeTS.z > 0.05) {
                objUV = objectLiteParallax(length(v_worldPos), v_uv, objGx, objGy, eyeTS, inst.tex.w, smpIdx);
            }
        }
        if (inst.tex.x != 0u)
            diffSample = isParallax ? sampleBindlessGrad(inst.tex.x, smpIdx, objUV, objGx, objGy) : sampleBindless(inst.tex.x, smpIdx, v_uv, mipBias);

#ifndef GPU_WORLD_OPAQUE
        const float alphaFw = fwidth(diffSample.a);

        if (alphaTest) {
            const bool hasVAlpha = inst.bmin.w < -1.0;
            const float alphaRefVal = hasVAlpha ? (-inst.bmin.w - 2.0) : inst.bmin.w;
            float cutAlpha = hasVAlpha ? (diffSample.a * v_color.a) : diffSample.a;
            if (f.texParams.y > 0.5) {
                // FarCoverage (mirrors AlphaHash.hlsl AlphaCutCoverage)
                if (f.alphaHash.w > 0.0 && f.alphaHash.x < 1.5 && inst.tex.x != 0u) {
                    const float q = floor(f.alphaHash.w * 0.5);
                    const float scale = f.alphaHash.w - 2.0 * q;
                    const vec2 texSz = vec2(textureSize(sampler2D(u_textures[nonuniformEXT(inst.tex.x)], u_samplers[0]), 0));
                    const vec2 dx = duv1 * texSz;
                    const vec2 dy = duv2 * texSz;
                    const float footprint = max(dot(dx, dx), dot(dy, dy));
                    const float mip = 0.5 * log2(max(footprint, 1.0e-12)) + mipBias;
                    cutAlpha = clamp(cutAlpha * (1.0 + max(mip, 0.0) * scale), 0.0, 1.0);
                }
                // SmoothCutouts hashed alpha test (mirrors AlphaHash.hlsl AlphaHash)
                if (f.alphaHash.x > 0.5) {
                    const float style = floor(f.alphaHash.z * (1.0 / 16.0));
                    const float width = max(alphaFw * (f.alphaHash.z - 16.0 * style), 1.0 / 255.0);
                    const float band = style > 5.5 ? 3.0 : style > 4.5 ? 1.5 : style > 2.5 ? 2.0 : 1.0;
                    const float ref = alphaRefVal;
                    const float soft = clamp((cutAlpha - ref) * band + ref, 0.0, 1.0);
                    const float coverage = (f.alphaHash.x > 1.5) ? soft : clamp((cutAlpha - ref) / width + 0.5, 0.0, 1.0);
                    const vec2 vpos = gl_FragCoord.xy - vec2(0.5);
                    const vec2 p = vpos + (style < 0.5 ? f.alphaHash.y : 0.0);
                    const float noise = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))) + (style < 0.5 ? 0.0 : f.alphaHash.y));
                    cutAlpha = (coverage > noise) ? 1.0 : -1.0;
                }
            }
            if (cutAlpha < alphaRefVal)
                discard;
        }
#endif

        if (inst.tex.y != 0u) {
            normSample = isParallax ? sampleBindlessGrad(inst.tex.y, smpIdx, objUV, objGx, objGy) : sampleBindless(inst.tex.y, smpIdx, v_uv, mipBias);
            hasNormTex = true;
        }
    }

    const vec3 albedoStored = hasVColor ? (diffSample.rgb * v_color.rgb) : diffSample.rgb;
    const float gamma = f.ambientColor.w;
    const float invGamma = f.fogParams.w;
    vec3 baseColor = (gamma > 1.0) ? pow(max(albedoStored, vec3(0.0)), vec3(gamma)) : albedoStored;
    const float matClassPre = float((flags >> 8u) & 0xFu);
    const bool isActorGear = (matClassPre > 1.5 && matClassPre < 2.5) || ((flags & GW_FLAG_SKINNED) != 0u);
    if (isTerrainSplat) {
        baseColor = macroVary(baseColor, v_worldPos.xy + f.camWorldPos.xy);
    } else if (!isActorGear && !isOuterGrass && !isOuterBush && !isOuterWater && f.dustData.x > 0.0) {
        baseColor = dustCover(baseColor, smoothN, v_worldPos);
    }

    // Normal-mapped shading normal (object-space MSN when flagged, else tangent-space CapturedDerivFrame)
    vec3 shadeN = smoothN;
    if (hasNormTex) {
        if ((flags & GW_FLAG_SKINNED) == 0u && (flags & GW_FLAG_MODEL_SPACE_NORM) != 0u) {
            const vec3 msN = normSample.xyz * 2.0 - 1.0;
            const vec3 wMsn = vec3(dot(inst.row0.xyz, msN), dot(inst.row1.xyz, msN), dot(inst.row2.xyz, msN));
            const float msnLen2 = dot(wMsn, wMsn);
            if (msnLen2 > 1.0e-6) {
                shadeN = wMsn * inversesqrt(msnLen2);
                if (dot(shadeN, smoothN) < 0.0) shadeN = -shadeN;
            }
        } else {
            vec3 tsN = normSample.xyz * 2.0 - 1.0;
            const vec3 dp2perp = cross(dp2, smoothN);
            const vec3 dp1perp = cross(smoothN, dp1);
            const vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
            const vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
            const float invmax = inversesqrt(max(max(dot(t, t), dot(b, b)), 1.0e-30));
            shadeN = normalize((t * tsN.x + b * tsN.y) * (-invmax) + smoothN * tsN.z);
        }
    }

    // Canonical GpuMaterialDesc lookup (non-terrain/non-water objects)
    const uint matIdx = (!isTerrainSplat && !isOuterWater && inst.matParams2.y > 0.5) ? uint(inst.matParams2.y + 0.5) : 0u;
    const GpuMaterialDesc mat = materials[matIdx];
    const uint matFlags = mat.meta.w;
    const uint rmaosSlot = mat.meta.x;
    const uint envMaskSlot = mat.meta.y;

    // Ambient lighting (flat ambient + SH skylight in exteriors, scaled by _rmaos occlusion when present)
    const bool hasRmaos = !isTerrainSplat && (rmaosSlot != 0u);
    vec4 rmaos = vec4(1.0, 0.0, 1.0, 1.0);
    float rmaosAmb = 1.0;
    if (hasRmaos) {
        rmaos = sampleBindless(rmaosSlot, smpIdx, objUV, mipBias);
        if ((matFlags & GW_MAT_HAS_RULE) != 0u && mat.pbr0.z <= 0.0) {
            if (rmaos.g > 0.10 && rmaos.g < 0.62 && mat.pbr0.x > 0.0)
                rmaos.r = max(rmaos.r, mat.pbr0.x * 0.85);
            rmaos.g *= smoothstep(0.58, 0.75, rmaos.g);
        }
        rmaosAmb = mix(1.0, rmaos.b, clamp(mat.pbr1.y, 0.0, 1.0));
    }
    vec3 lighting;
    if (isTerrainSplat) {
        const float lumaVal = dot(baseColor, vec3(0.2126, 0.7152, 0.0722));
        const vec3 graded = mix(vec3(lumaVal), baseColor, f.terrainData.w);
        vec3 terAmb = f.terrainAmbient.rgb * f.terrainData.x;
        if (isExterior && f.terrainData.z > 0.0) {
            vec3 skyT = skyTerrainRadiance(smoothN);
            if (gamma > 1.0) skyT = pow(max(skyT, vec3(0.0)), vec3(gamma));
            terAmb += skyT * f.terrainData.z;
        }
        lighting = terAmb * graded;
    } else {
        lighting = f.ambientColor.rgb * f.misc2.x * baseColor * rmaosAmb;
        if (isExterior && f.sunDir.w > 0.0) {
            vec3 sky = skyAmbientRadiance(smoothN);
            if (gamma > 1.0) sky = pow(max(sky, vec3(0.0)), vec3(gamma));
            lighting += sky * f.sunDir.w * baseColor * rmaosAmb;
        }
    }

    // Emissive / glow-map contribution
    const vec3 emitCol = isTerrainSplat ? vec3(0.0) : vec3(inst.matParams.z, inst.matParams.w, inst.matParams2.x);
    float glowDecouple = 0.0;
    if (!isTerrainSplat && hasGlow && inst.tex.z != 0u) {
        const vec3 glowTex = isParallax ? sampleBindlessGrad(inst.tex.z, smpIdx, objUV, objGx, objGy).rgb : sampleBindless(inst.tex.z, smpIdx, v_uv, mipBias).rgb;
        const vec3 glowRaw = glowTex * emitCol;
        const float glowScale = max(f.pbrEnv.x - 1.0e-4, 0.0);
        glowDecouple = (glowScale > 0.0) ? clamp(max(glowRaw.r, max(glowRaw.g, glowRaw.b)), 0.0, 1.0) : 0.0;
        const vec3 glowLin = (gamma > 1.0) ? pow(max(glowRaw, vec3(0.0)), vec3(gamma)) : glowRaw;
        lighting = lighting * (1.0 - glowDecouple) + baseColor * glowLin * (glowScale > 0.0 ? glowScale : 1.0);
    } else if (any(greaterThan(emitCol, vec3(0.0)))) {
        const float emitPeak = max(emitCol.r, max(emitCol.g, emitCol.b));
        const float emitScale = max(emitPeak, 1.0);
        const vec3 emitNorm = emitCol / emitScale;
        vec3 emitLin = ((gamma > 1.0) ? pow(max(emitNorm, vec3(0.0)), vec3(gamma)) : emitNorm) * min(emitScale, 4.0);
        lighting += baseColor * emitLin;
    }

    // Fog in stored curve + LinearSceneOut decode
    vec3 shaded = (gamma > 1.0) ? pow(max(lighting, vec3(0.0)), vec3(invGamma)) : lighting;
    float fogKeep = 1.0;
    if (f.fogColor.w > 0.5) {
        const float dist = length(v_worldPos);
        const float rawFog = clamp((dist - f.fogParams.x) * f.fogParams.y, 0.0, 1.0);
        const float fogAmt = (rawFog > 0.0) ? pow(rawFog, max(f.fogParams.z, 1.0e-4)) : 0.0;
        shaded = mix(shaded, f.fogColor.rgb, fogAmt);
        fogKeep = 1.0 - fogAmt;
    }

    const int dbg = int(f.misc.y + 0.5);
    if (dbg == 1) {
        shaded = vec3(0.15, 0.85, 0.95);
    } else if (dbg == 2) {
        shaded = (pc.params.x == 1u) ? vec3(0.15, 0.90, 0.25) : vec3(0.95, 0.85, 0.15);
    }

    vec3 outColor = (f.misc.z > 0.5 && gamma > 1.0) ? pow(max(shaded, vec3(0.0)), vec3(gamma)) : shaded;

    // Roughness, env/rule/_rmaos metalness, VanillaBridge & GBufferV2 packing
    const float gloss = normSample.a;
    float rough = isTerrainSplat
        ? clamp((1.0 - gloss) * f.terrainData.y, 0.0, 1.0)
        : clamp(max(0.043, 1.0 - gloss) * f.misc2.y, 0.02, 1.0);
    const bool hasRoughRule = !isTerrainSplat && (mat.pbr0.x >= 0.0);
    if (hasRoughRule) {
        rough = clamp(mix(mat.pbr0.x, mat.pbr0.y, clamp(1.0 - gloss, 0.0, 1.0)), 0.02, 1.0);
    }

    float bridgeT = 0.0;
    float bridgeTMap = 0.0;
    float bridgeRough = rough;
    float bridgeF0 = 0.04;
    if (!isTerrainSplat && hasSpec && f.vanillaBridge.x > 0.0) {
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
    const bool ruleReflective = (matFlags & GW_MAT_RULE_REFLECTIVE) != 0u;
    bool outSpecBit = isTerrainSplat ? true : (hasSpec || hasRmaos || ruleReflective);
    if (!isTerrainSplat && !hasSpec && deferredSheen > 0.0) {
        outSpecBit = true;
        rough = deferredSheen;
    }

    float metal = 0.0;
    if (!isTerrainSplat) {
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
                    ? sampleBindless(envMaskSlot, smpIdx, objUV, mipBias).r
                    : mix(gloss, 1.0, mat.pbr1.x);
                metal = clamp(mat.pbr0.w * envMaskVal, 0.0, 1.0) * f.pbrEnv.w;
            } else if (metalMode == 3) {
                metal = clamp(mat.pbr0.z, 0.0, 1.0);
            } else if (metalMode == 2 && envMaskSlot != 0u) {
                metal = clamp(sampleBindless(envMaskSlot, smpIdx, objUV, mipBias).r * mat.pbr0.z, 0.0, 1.0);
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
                ? sampleBindless(envMaskSlot, smpIdx, objUV, mipBias).r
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
                const float maskR = sampleBindless(envMaskSlot, smpIdx, objUV, mipBias).r;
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
    }

    const vec3 outAlbedo = baseColor * (1.0 - glowDecouple);
    rough = mix(rough, 1.0, glowDecouple);
    metal *= (1.0 - glowDecouple);

    const float gbv2Rough = (noHighlight && metal <= 0.0) ? (-2.0 - rough) : rough;

    const float matClass = matClassPre;
    const float specBit  = outSpecBit ? 16.0 : 0.0;
    const float farLandMark = 0.0;
    const vec2 shadeOct  = encodeNormal(shadeN);
    const vec2 smoothOct = encodeNormal(smoothN);

    float sCode = 0.0;
    if (!isTerrainSplat && (hasRmaos || bridgeT > 0.001)) {
        const float plainF0 = hasRmaos ? (0.04 * rmaos.a) : 0.04;
        const float cappedBridgeF0 = min(bridgeF0, f.vanillaBridge.z);
        const float f0 = max(mix(plainF0, cappedBridgeF0, bridgeT), 0.02) * (1.0 - glowDecouple);
        sCode = 1.0 + floor(clamp(f0 * 12.5, 0.0, 1.0) * 8.0 + 0.5);
    }
    float sunVis = 1.0;
    if (!isTerrainSplat && hasRmaos && f.microShadow.x > 0.0 && f.microShadow.z < 1.5) {
        const float aoStrMs = clamp(mat.pbr1.y, 0.0, 4.0);
        const float msAO = clamp(1.0 - (1.0 - rmaos.b) * f.microShadow.x * aoStrMs, 0.0, 1.0);
        if (msAO < 1.0) {
            const vec3 Lsun = normalize(f.sunDir.xyz);
            const float msShade = clamp(abs(dot(shadeN, Lsun)) + 2.0 * msAO * msAO - 1.0, 0.0, 1.0);
            sunVis *= msShade + (1.0 - msShade) * f.microShadow.y;
        }
    }
    const float vCode = floor((1.0 - clamp(sunVis, 0.0, 1.0)) * 47.0 + 0.5);
    const float qCode = 48.0 * sCode + vCode;
    // All GDW geometry (including actor gear / weapons / skinned actors) is 100% deferred:
    // keep normAlpha < 1.5 so DeferredLamps lights it (DeferredLamps clips norm4.a >= 1.5 as forward-lit).
    // Actor gear exclusion for dust/wetness/puddles/snow stays handled via !isActorGear and matClass == 2 in o_material.r.
    const float normAlpha = (qCode > 0.0) ? (1.0 + qCode / 1024.0) : 1.0;
    const bool outerWetLand = isTerrainSplat && (f.vanillaBridge.w > 0.5);
    const float matR = outerWetLand ? 4.5 : (matClass + specBit + farLandMark + 0.49 * metal);

    o_color    = vec4(outColor, 1.0);
    o_albedo   = vec4(outAlbedo, (hasSun ? 1.0 : 3.0) + fogKeep);
    o_material = vec4(matR, shadeOct.x, gbv2Rough, shadeOct.y);
    o_normal   = vec4(smoothOct.x, smoothOct.y, min(length(v_worldPos), 65000.0), normAlpha);
}
