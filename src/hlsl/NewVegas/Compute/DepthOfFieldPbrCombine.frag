// Modern PBR DOF Pass 5: Full-Resolution Physically Based Composite (into FrameChain).
// Blends sharp full-res frame -> far bokeh -> near foreground bokeh cleanly in linear space,
// preserving razor-sharp Pip-Boy and weapon sights with zero edge halos.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "DepthOfFieldPbr.glsl"

layout(set = 1, binding = 0) uniform texture2D t_source;         // Full-res sharp original image (display gamma)
layout(set = 1, binding = 1) uniform texture2D t_far;            // Half-res filtered far bokeh (linear HDR)
layout(set = 1, binding = 2) uniform texture2D t_near;           // Half-res filtered near bokeh (linear HDR + alpha)
layout(set = 1, binding = 3) uniform texture2D t_combinedDepth;  // CombineDepth linear R32F
layout(set = 1, binding = 4) uniform texture2D t_vmDepth;        // Raw 1st-person ViewModel INTZ depth
layout(set = 1, binding = 5) uniform texture2D t_focus;          // 1x1 focus state (r = focusMeters)

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_color;

void main() {
    vec4 src = textureLod(sampler2D(t_source, PBR_POINT), uv, 0.0);
    float focusMeters = max(textureLod(sampler2D(t_focus, PBR_POINT), vec2(0.5), 0.0).r, 0.15);

    float dUnits, vmUnits;
    bool isVm;
    PbrSampleDepth(t_combinedDepth, t_vmDepth, uv, dUnits, isVm, vmUnits);
    float coc = PbrComputeSignedCoC(uv, dUnits, isVm, vmUnits, focusMeters);

    // Optional debug visualization (DebugView: 1 = signed CoC, 2 = focus plane highlight, 3 = near/far fields)
    if (pc.passMode == 1u) {
        float norm = coc / max(pc.lens.w, 1.0);
        vec3 dbg = (norm < 0.0) ? vec3(0.0, 0.85, 1.0) * saturate(-norm) : vec3(1.0, 0.35, 0.05) * saturate(norm);
        if (abs(coc) < 0.5) dbg = vec3(0.1, 0.95, 0.25);
        o_color = vec4(mix(src.rgb * 0.35, dbg, 0.75), src.a);
        return;
    }

    vec3 sharpLin = max(linearize(max(src.rgb, vec3(0.0))), vec3(0.0));
    vec4 farTap   = textureLod(sampler2D(t_far,  PBR_LINEAR), uv, 0.0);
    vec4 nearTap  = textureLod(sampler2D(t_near, PBR_LINEAR), uv, 0.0);

    // Smooth optical transition from full-res sharp into half-res far bokeh (0.5..2.0 px CoC).
    float farBlend = smoothstep(0.45, 2.0, max(coc, 0.0));
    vec3 result = mix(sharpLin, farTap.rgb, farBlend);

    // Composite foreground near-field bokeh over sharp + far:
    // Protect sharp Pip-Boy & sharp hip-fire/sight-center viewmodel pixels from receiving world near-blur bleed.
    float vmProtect = 1.0;
    if (isVm) {
        if (pc.pipboy.x > 0.001) {
            vmProtect = 0.0;
        } else if (FlagFirstPerson()) {
            // Only let near-field bokeh act on viewmodel pixels that themselves have near CoC
            // (so sharp hip-fire weapon and sharp ADS center sight picture never get smeared).
            vmProtect = smoothstep(0.15, 1.25, -coc);
        }
    }

    float nearAlpha = saturate(nearTap.a) * vmProtect;
    result = mix(result, nearTap.rgb, nearAlpha);

    vec3 outSrgb = delinearize(max(result, vec3(0.0)));
    if (any(isnan(outSrgb)) || any(isinf(outSrgb))) outSrgb = src.rgb;
    o_color = vec4(outSrgb, src.a);
}
