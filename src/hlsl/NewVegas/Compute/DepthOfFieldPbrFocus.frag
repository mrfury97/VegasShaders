// Modern PBR DOF Pass 0: Smooth Diopter Autofocus (1x1 G32R32F ping-pong).
// Samples raw WORLD depth (never overwritten by 1st-person weapons/Pip-Boy) across a center-weighted
// 21-tap Gaussian grid, narrowing tightly during ADS so focus locks cleanly onto the target behind sights.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "DepthOfFieldPbr.glsl"

layout(set = 1, binding = 0) uniform texture2D t_worldDepth;   // Raw world INTZ depth (excludes weapon/Pip-Boy)
layout(set = 1, binding = 1) uniform texture2D t_prevFocus;    // Last frame's 1x1 focus state (r=meters, g=diopters)

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_focus;

void main() {
    float minF = max(pc.focus.y, 0.15);
    float maxF = max(pc.focus.z, minF + 1.0);

    // Manual focus override if requested (> 0 m).
    if (pc.focus.w > 0.001) {
        float mf = clamp(pc.focus.w, minF, maxF);
        o_focus = vec4(mf, 1.0 / mf, 0.0, 1.0);
        return;
    }

    float ads = saturate(pc.weapon.y);
    // Tighten autofocus sampling footprint during ADS so narrow sights lock onto the exact target.
    float radius = mix(0.036, 0.010, ads);
    vec2 aspectScale = vec2(pc.res.y * pc.res.z, 1.0); // (H/W, 1) for circular screen-space grid

    // Center tap + 2 concentric rings (8 inner + 12 outer = 21 taps), center-weighted in diopters.
    vec2 centerUV = vec2(0.5) - pc.jitter.xy;
    float sumDiopter = 0.0;
    float sumWeight = 0.0;

    // Center tap (highest weight so crosshair target dominates)
    {
        vec2 wuv = clamp(centerUV * pc.worldRect.xy, vec2(0.0), max(pc.worldRect.xy, vec2(1.0e-4)));
        float raw = textureLod(sampler2D(t_worldDepth, PBR_POINT), wuv, 0.0).x;
        float vz = PbrViewZFromRaw(raw, pc.depthCfg.x, pc.depthCfg.y);
        float m = clamp(vz * MetersPerUnit, minF, maxF);
        float w = 4.0;
        sumDiopter += (1.0 / m) * w;
        sumWeight += w;
    }

    // Ring 1 (8 taps at 0.45 * radius)
    for (int i = 0; i < 8; i++) {
        float a = float(i) * (6.283185307 / 8.0);
        vec2 off = vec2(cos(a), sin(a)) * (0.45 * radius) * aspectScale;
        vec2 wuv = clamp((centerUV + off) * pc.worldRect.xy, vec2(0.0), max(pc.worldRect.xy, vec2(1.0e-4)));
        float raw = textureLod(sampler2D(t_worldDepth, PBR_POINT), wuv, 0.0).x;
        float vz = PbrViewZFromRaw(raw, pc.depthCfg.x, pc.depthCfg.y);
        float m = clamp(vz * MetersPerUnit, minF, maxF);
        float w = 1.5;
        sumDiopter += (1.0 / m) * w;
        sumWeight += w;
    }

    // Ring 2 (12 taps at 1.0 * radius)
    for (int i = 0; i < 12; i++) {
        float a = float(i) * (6.283185307 / 12.0) + 0.261799;
        vec2 off = vec2(cos(a), sin(a)) * radius * aspectScale;
        vec2 wuv = clamp((centerUV + off) * pc.worldRect.xy, vec2(0.0), max(pc.worldRect.xy, vec2(1.0e-4)));
        float raw = textureLod(sampler2D(t_worldDepth, PBR_POINT), wuv, 0.0).x;
        float vz = PbrViewZFromRaw(raw, pc.depthCfg.x, pc.depthCfg.y);
        float m = clamp(vz * MetersPerUnit, minF, maxF);
        float w = 0.5;
        sumDiopter += (1.0 / m) * w;
        sumWeight += w;
    }

    float targetDiopter = clamp(sumDiopter / max(sumWeight, 1.0e-4), 1.0 / maxF, 1.0 / minF);
    float prevDiopter = textureLod(sampler2D(t_prevFocus, PBR_POINT), vec2(0.5), 0.0).g;

    float smoothDiopter = (FlagResetFocus() || prevDiopter <= 1.0e-5 || isnan(prevDiopter) || isinf(prevDiopter))
        ? targetDiopter
        : mix(prevDiopter, targetDiopter, saturate(pc.focus.x));

    float focusMeters = clamp(1.0 / max(smoothDiopter, 1.0e-5), minF, maxF);
    o_focus = vec4(focusMeters, smoothDiopter, 0.0, 1.0);
}
