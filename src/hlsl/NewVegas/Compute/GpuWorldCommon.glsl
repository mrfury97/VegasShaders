// Shared std430 layouts for GPU-driven static world rendering (1.9-gpuworld).
// Must match structs in src/core/GpuDrivenWorld.cpp byte-for-byte.

struct GpuWorldVertex {
    vec4  pos_u;     // xyz = object-space pos, w = u
    vec4  norm_v;    // xyz = object-space smooth normal, w = v
    vec4  tan_sign;  // xyz = object-space tangent, w = hasTangent (1.0 or 0.0)
    uvec4 extra;     // x = packed ABGR vertex color, y = packed 4xuint8 local bone indices, z = packed 4xunorm8 bone weights, w = 0
}; // 64 bytes

struct GpuOuterVertex {
    float px, py, pz; // object-space pos (explicit float3 avoids std430 vec3 padding ambiguity)
    uint  uvHalf;     // packHalf2x16(u, v)
    uint  normOct;    // packSnorm2x16(octEncode(normal))
    uint  tanSnorm;   // packSnorm4x8(tan.xyz, hasTangent)
    uint  color;      // packed D3DCOLOR (A<<24 | R<<16 | G<<8 | B)
    uint  splat;      // packed 4xuint8 terrain splat weights
}; // 32 bytes

vec3 UnpackOctSnorm2x16(uint p) {
    vec2 e = unpackSnorm2x16(p);
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return normalize(n);
}

struct GpuWorldInstance {
    vec4  row0;       // cam-rel object->world affine row 0
    vec4  row1;       // cam-rel object->world affine row 1
    vec4  row2;       // cam-rel object->world affine row 2
    vec4  bmin;       // xyz = object-space AABB min, w = alphaRef (0..1)
    vec4  bmax;       // xyz = object-space AABB max, w = instance fade alpha (0..1, 1.0 = solid)
    uvec4 geom;       // x = firstIndex, y = indexCount, z = vertexOffset, w = flags
    uvec4 tex;        // x = diffuseSlot, y = normalSlot, z = glowSlot, w = envMaskSlot
    vec4  matParams;  // x = rule roughMin (<0: none), y = envStrength (or rule metal), z = emitR, w = emitG
    vec4  matParams2; // x = emitB, y = envNoMask, z = specPower, w = rule roughMax
}; // 144 bytes

struct DrawIndexedIndirectCmd {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
}; // 20 bytes

struct GpuWorldFrame {
    vec4  vpRows[4];       // columns of WorldViewProjMatrix (cam-rel world -> D3D9 clip)
    vec4  frustumPlanes[6];// normalized frustum planes in cam-rel world space
    vec4  hizOrigin;       // xyz = curCam - prevCam, w = prevHizValid (> 0.5)
    vec4  hizSide;         // xyz = prevView.side * fu, w = Ou
    vec4  hizUp;           // xyz = prevView.up * (-fv), w = Ow
    vec4  hizFwd;          // xyz = prevView.fwd, w = prevView.n
    vec4  hizDim;          // x = prevW0, y = prevH0, z = curW0, w = curH0
    uvec4 prevHizLvl[6];   // x = off, y = w, z = h, w = 0
    uvec4 curHizLvl[6];    // x = off, y = w, z = h, w = 0
    vec4  ambientColor;    // rgb = cell ambient (linear), w = linearGamma
    vec4  fogColor;        // rgb = fog color (stored), w = fogEnabled
    vec4  fogParams;       // x = fogStart, y = invFogRange, z = fogPower, w = invLinearGamma
    vec4  skySH[9];        // TESR_SkyIrradianceObjects[0..8]
    vec4  sunDir;          // xyz = sunDir, w = linScaleSky
    vec4  misc;            // x = instanceCount, y = debugMode, z = linearSceneOut, w = deferredSheen
    vec4  misc2;           // x = linScaleAmbient, y = pbrRoughnessScale, z = twoPassEnabled, w = maxDrawCap
    vec4  viewport;        // x = rectW, y = rectH, z = depthTexW, w = depthTexH
    vec4  pbrEnv;          // x = glowScale (TESR_LinearScales.w), y = metalLookBare, z = metalLookPolished, w = pbrMetalStrength
    vec4  alphaHash;       // AlphaHash::Constant (x=mode, y=noiseOffset, z=edgeWidth+16*style, w=farCoverage)
    vec4  texParams;       // x = mipBias (TAAEffect::WorldMipBias(), <= 0), y = alphaHashLive (0/1), z = waterTimeSec, w = waterReflectivity
    vec4  terrainSkySH[9]; // TESR_SkyIrradianceTerrain[0..8]
    vec4  terrainData;     // x = LinScale(Data.w), y = Data.y (roughScale), z = LinScale(SkyData.x), w = ExtraData.y (saturation)
    vec4  terrainAmbient;  // rgb = linearized sunAmbient, w = reversedDepth (1.0/0.0)
    vec4  terrainMacro;    // TESR_TerrainMacroData (x=strength, y=1/size, z=brightness, w=tint)
    vec4  camWorldPos;     // xyz = sCamOrigin, w = isOuterPass (1.0 outer, 0.0 near)
    vec4  outerObjClip;    // x = outerObjRadius (0 off), y = invFeather, z = ditherFrameOff, w = active
    vec4  outerTerClip;    // x = outerTerRadius (0 off), y = invFeather, z = ditherFrameOff, w = active
    vec4  outerGrassFade;  // x = innerStart, y = innerEnd, z = outerStart, w = outerEnd
    vec4  vanillaBridge;   // x = amount (0..1, 0 off), y = overMaps (0/1), z = dielectricMax, w = wetNow (0/1)
    vec4  dustData;        // TESR_DustData: x=amount (0 off), y=1/size, z=upFrom, w=upFull
    vec4  dustColor;       // TESR_DustColor: rgb=linear dust color, w=patchiness
    vec4  dustOrigin;      // TESR_DustOrigin: xyz=camWorldPos, w=variation
    vec4  microShadow;     // TESR_MicroShadow: x=strength, y=bounce, z=flags (<1.5 microShadow on), w=parallaxShadowOff
    vec4  terrainVarData;  // TESR_TerrainVariationData: x=latticeScale (0 off), y=heightInfluence, z=startDist, w=fadeRange
    vec4  terrainVarExtra; // TESR_TerrainVariationExtra: x=normalMapsOn
    vec4  parallaxData;    // TESR_ParallaxData: x=heightScale (0 off), y=pbrOn, z=0, w=parallaxLite
    vec4  outerDelta;      // xyz = curCam - outerAnchor, w = unused
    vec4  pbrMetal;        // TESR_PBRMetal (x=worldStrength, y=worldGreyMetal, z=colourStart, w=colourEnd) (total 1152 bytes)
};

// Canonical GPU material descriptor (std430, 48 bytes = 3 x 16B, matching C++ MaterialResolver::GpuMaterialDesc)
struct GpuMaterialDesc {
    uvec4 meta; // x=rmaosSlot, y=envMaskSlot, z=coatSlot, w=flags | (metalMode << 8)
    vec4  pbr0; // x=roughMin, y=roughMax, z=metalStrength, w=envScale
    vec4  pbr1; // x=envNoMask, y=rmaosAoStr, z=reflMult, w=clearcoat
};

#define GW_MAT_HAS_RULE           0x0001u
#define GW_MAT_USE_ENV_MAP        0x0002u
#define GW_MAT_RMAOS_METAL_MAP    0x0004u
#define GW_MAT_REPLACE_AUTHORED   0x0008u
#define GW_MAT_RULE_REFLECTIVE    0x0010u
#define GW_MAT_HAS_COAT           0x0020u

// geom.w flags:
// bit 0: twoSided
// bit 1: alphaTest
// bit 2: specular
// bit 3: hasSun
// bit 4: clampU
// bit 5: clampV
// bit 6: hasTangent
// bit 7: noHighlight
// bits 8..11: materialClass (1..15)
// bit 12: hasVColor
// bit 13: isExterior
// bit 14: envMapped (FromGameData)
// bit 15: hasGlow (tex[2])
// bit 16: skinned (BonesBuf palette)
// bits 17..30: boneBase when skinned (0..16383, 14-bit)
// rigid outer pass: bits 17..19 = outerGrass/outerBush/outerWater
// rigid near pass: bit 28 = GW_FLAG_DECAL, bit 29 = GW_FLAG_PARALLAX, bit 30 = GW_FLAG_PLANT_WIND (bits 17..29 = windSlot, vec4Base = windSlot * 6), bit 31 = GW_FLAG_MODEL_SPACE_NORM
#define GW_FLAG_TWO_SIDED        0x0001u
#define GW_FLAG_ALPHA_TEST       0x0002u
#define GW_FLAG_SPECULAR         0x0004u
#define GW_FLAG_HAS_SUN          0x0008u
#define GW_FLAG_CLAMP_U          0x0010u
#define GW_FLAG_CLAMP_V          0x0020u
#define GW_FLAG_HAS_TANGENT      0x0040u
#define GW_FLAG_NO_HIGHLIGHT     0x0080u
#define GW_FLAG_HAS_VCOLOR       0x1000u
#define GW_FLAG_IS_EXTERIOR      0x2000u
#define GW_FLAG_ENV_MAPPED       0x4000u
#define GW_FLAG_HAS_GLOW         0x8000u
#define GW_FLAG_SKINNED          0x00010000u
#define GW_FLAG_OUTER_GRASS      0x00020000u
#define GW_FLAG_OUTER_BUSH       0x00040000u
#define GW_FLAG_OUTER_WATER      0x00080000u
#define GW_FLAG_DECAL            0x10000000u
#define GW_FLAG_PARALLAX         0x20000000u
#define GW_FLAG_PLANT_WIND       0x40000000u
#define GW_FLAG_MODEL_SPACE_NORM 0x80000000u

vec3 plantWindMove(vec3 p, vec4 pA, vec4 pB, vec4 pC, vec4 pD, vec4 pE, vec4 pF) {
    const float h = dot(p, pE.xyz) + pE.w;
    float w = clamp(h * pA.w, 0.0, 1.0);
    w *= w;
    const float front = 0.5 + 0.5 * sin(pB.w - dot(p, pB.xyz));
    const float patchW = 0.75 + 0.25 * sin(pC.w - dot(p, pC.xyz));
    const float flPhase = pD.w + dot(p, pD.xyz);
    const float along = (pA.y * front * front * patchW + pA.z * sin(flPhase)) * w;
    const float across = pA.z * 0.5 * cos(flPhase) * w;
    const float s2 = max(dot(pE.xyz, pE.xyz), 1.0e-8);
    const vec3 side = cross(pE.xyz, pF.xyz) * inversesqrt(s2);
    const float drop = min((along * along + across * across) * 0.5 / max(h, 1.0), max(h, 0.0));
    return pF.xyz * along + side * across - pE.xyz * (drop / s2);
}
