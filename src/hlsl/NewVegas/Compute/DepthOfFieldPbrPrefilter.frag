// Modern PBR DOF Pass 1: CoC + Karis Anti-Flicker Linear Prefilter & Half-Res Downsample (2 MRTs).
// Reads full-res sharp frame + CombinedDepth + ViewModelDepth + 1x1 focus state, outputs:
//   MRT 0 (o_color): Karis-weighted linear HDR RGB + signed CoC in alpha (full-res px)
//   MRT 1 (o_coc):   x = max near CoC (>=0), y = max far CoC (>=0), z = min depth (m), w = max abs CoC
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "DepthOfFieldPbr.glsl"

layout(set = 1, binding = 0) uniform texture2D t_source;         // Full-res sharp scene (display gamma)
layout(set = 1, binding = 1) uniform texture2D t_combinedDepth;  // CombineDepth linear R32F
layout(set = 1, binding = 2) uniform texture2D t_vmDepth;        // Raw 1st-person ViewModel INTZ depth
layout(set = 1, binding = 3) uniform texture2D t_focus;          // 1x1 focus state (r = focusMeters)

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_coc;

void main() {
    float focusMeters = max(textureLod(sampler2D(t_focus, PBR_POINT), vec2(0.5), 0.0).r, 0.15);
    vec2 px = pc.res.zw;
    vec2 baseUV = (floor(gl_FragCoord.xy) * 2.0 + 0.5) * px;

    vec2 offs[4] = vec2[4](
        vec2(0.0, 0.0),
        vec2(px.x, 0.0),
        vec2(0.0, px.y),
        vec2(px.x, px.y)
    );

    vec3 cLin[4];
    float coc[4];
    float depthM[4];
    float maxNear = 0.0;
    float maxFar = 0.0;
    float minDepth = 1.0e6;
    float maxAbs = 0.0;

    for (int i = 0; i < 4; i++) {
        vec2 suv = clamp(baseUV + offs[i], vec2(0.0), vec2(1.0));
        vec3 srgb = textureLod(sampler2D(t_source, PBR_POINT), suv, 0.0).rgb;
        cLin[i] = max(linearize(max(srgb, vec3(0.0))), vec3(0.0));

        float dUnits, vmUnits;
        bool isVm;
        PbrSampleDepth(t_combinedDepth, t_vmDepth, suv, dUnits, isVm, vmUnits);
        coc[i] = PbrComputeSignedCoC(suv, dUnits, isVm, vmUnits, focusMeters);
        depthM[i] = (isVm ? vmUnits : dUnits) * MetersPerUnit;

        maxNear = max(maxNear, max(-coc[i], 0.0));
        maxFar  = max(maxFar,  max( coc[i], 0.0));
        maxAbs  = max(maxAbs,  abs(coc[i]));
        minDepth = min(minDepth, depthM[i]);
    }

    // Karis anti-flicker luma weighting + subtle CoC weighting so sharp foreground pixels do not bleed
    // into blurred background texels inside the same 2x2 block.
    vec3 sumRGB = vec3(0.0);
    float sumW = 0.0;
    float sumCoC = 0.0;
    for (int i = 0; i < 4; i++) {
        float kw = PbrKarisWeight(cLin[i]);
        // Weight slightly by CoC similarity to the block's dominant blur field
        float fieldW = (maxNear > 0.5) ? (0.25 + saturate(-coc[i] / max(maxNear, 1.0))) :
                       (maxFar  > 0.5) ? (0.25 + saturate( coc[i] / max(maxFar,  1.0))) : 1.0;
        float w = kw * fieldW;
        sumRGB += cLin[i] * w;
        sumCoC += coc[i] * fieldW;
        sumW += w;
    }

    float fieldSum = 0.0;
    for (int i = 0; i < 4; i++) {
        fieldSum += (maxNear > 0.5) ? (0.25 + saturate(-coc[i] / max(maxNear, 1.0))) :
                    (maxFar  > 0.5) ? (0.25 + saturate( coc[i] / max(maxFar,  1.0))) : 1.0;
    }

    vec3 outRGB = sumRGB / max(sumW, 1.0e-5);
    float outCoC = sumCoC / max(fieldSum, 1.0e-5);

    o_color = vec4(outRGB, outCoC);
    o_coc   = vec4(maxNear, maxFar, minDepth, maxAbs);
}
