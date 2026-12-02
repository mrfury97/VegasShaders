// Modern PBR DOF Pass 3: Separated Near & Far Concentric Aperture Bokeh Gather (half-res, 2 MRTs).
// Based on Jimenez (SIGGRAPH 2014) & Unreal Engine Diaphragm DOF:
//   - Concentric circular rings (19 / 37 / 61 taps by Quality) rotated per-pixel with IGN
//   - Polygonal aperture blade shaping (0=circle, 5..9=N-gon) + cat's-eye optical vignetting
//   - Strict foreground/background separation: background never bleeds onto sharp foreground or weapons,
//     while out-of-focus foreground objects bleed smoothly & translucently over sharp backgrounds
//   - Linear HDR highlight preservation with controllable BokehHighlight boost
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "DepthOfFieldPbr.glsl"

layout(set = 1, binding = 0) uniform texture2D t_prefilter;  // Half-res Karis linear RGB + signed CoC in A
layout(set = 1, binding = 1) uniform texture2D t_tile;       // 1/8-res dilated (maxNearCoC, maxAbsCoC)

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_far;   // rgb = gathered far linear HDR, a = center far CoC (full-res px)
layout(location = 1) out vec4 o_near;  // rgb = gathered near linear HDR, a = foreground coverage alpha [0..1]

void main() {
    vec4 center = textureLod(sampler2D(t_prefilter, PBR_POINT), uv, 0.0);
    vec2 tile = textureLod(sampler2D(t_tile, PBR_LINEAR), uv, 0.0).xy;
    float tileNearPx = tile.x;
    float tileMaxPx  = tile.y;

    // Fast early-out on completely sharp tiles (zero wasted gather work).
    if (tileMaxPx < 0.35) {
        o_far  = vec4(center.rgb, max(center.a, 0.0));
        o_near = vec4(0.0);
        return;
    }

    float centerCoC = center.a;
    float farRadiusHalf  = max(centerCoC, 0.0) * 0.5;
    float nearRadiusHalf = tileNearPx * 0.5;

    // Quality: 0 = 2 rings (19 taps), 1 = 3 rings (37 taps), 2 = 4 rings (61 taps)
    int rings = (pc.bokeh.w < 0.5) ? 2 : ((pc.bokeh.w < 1.5) ? 3 : 4);
    float ringScale = 1.0 / float(rings);
    float angleJitter = PbrIGN(floor(gl_FragCoord.xy)) * 6.283185307;
    float hlBoost = max(pc.bokeh.y, 0.0);

    vec3 farSum = vec3(0.0);
    float farW = 0.0;
    vec3 nearSum = vec3(0.0);
    float nearW = 0.0;
    float nearHits = 0.0;
    float totalTaps = 0.0;

    // Center tap contribution
    {
        float cHL = 1.0 + hlBoost * smoothstep(0.55, 2.2, luma(center.rgb));
        if (centerCoC > 0.1) {
            float fw = saturate(centerCoC * 0.5) * cHL;
            farSum += center.rgb * fw;
            farW += fw;
        }
        if (centerCoC < -0.1) {
            float nw = saturate(-centerCoC * 0.5) * cHL;
            nearSum += center.rgb * nw;
            nearW += nw;
            nearHits += saturate(-centerCoC * 0.35);
        }
        totalTaps += 1.0;
    }

    vec2 invHalf = pc.halfRes.zw;

    // Concentric rings: ring r has 6*r taps (ring 1: 6, ring 2: 12, ring 3: 18, ring 4: 24)
    for (int r = 1; r <= 4; r++) {
        if (r > rings) break;
        int count = 6 * r;
        float normR = float(r) * ringScale;
        float stepA = 6.283185307 / float(count);
        float ringAngleOff = angleJitter + float(r) * 0.5235988;

        for (int i = 0; i < 24; i++) {
            if (i >= count) break;
            float theta = ringAngleOff + float(i) * stepA;
            vec2 ap = PbrApertureOffset(normR, theta, uv);
            totalTaps += 1.0;

            // --- Far-field gather (only when this pixel is in the far field) ---
            if (farRadiusHalf > 0.25) {
                vec2 fOffPx = ap * farRadiusHalf;
                vec2 fUV = clamp(uv + fOffPx * invHalf, vec2(0.0), vec2(1.0));
                vec4 s = textureLod(sampler2D(t_prefilter, PBR_LINEAR), fUV, 0.0);
                // Strict foreground occlusion guard: ignore foreground/sharp pixels (s.a <= 0),
                // and weight by how much the sample's CoC overlaps this pixel's blur radius.
                if (s.a > 0.15) {
                    float sHalf = s.a * 0.5;
                    float distPx = length(fOffPx);
                    float cocCover = smoothstep(distPx - 0.75, distPx + 0.75, sHalf + 0.35);
                    float depthAgree = saturate(s.a / max(centerCoC, 0.5));
                    float hl = 1.0 + hlBoost * smoothstep(0.55, 2.2, luma(s.rgb));
                    float w = cocCover * depthAgree * hl;
                    farSum += s.rgb * w;
                    farW += w;
                }
            }

            // --- Near-field gather (only when tile has foreground CoC) ---
            if (nearRadiusHalf > 0.25) {
                vec2 nOffPx = ap * nearRadiusHalf;
                vec2 nUV = clamp(uv + nOffPx * invHalf, vec2(0.0), vec2(1.0));
                vec4 s = textureLod(sampler2D(t_prefilter, PBR_LINEAR), nUV, 0.0);
                if (s.a < -0.15) {
                    float sNearHalf = -s.a * 0.5;
                    float distPx = length(nOffPx);
                    // Sample's near bokeh disc covers this pixel if its radius >= distance to sample
                    float cover = smoothstep(distPx - 0.75, distPx + 0.75, sNearHalf + 0.5);
                    if (cover > 0.001) {
                        float hl = 1.0 + hlBoost * smoothstep(0.55, 2.2, luma(s.rgb));
                        float areaNorm = 1.0 / (sNearHalf * sNearHalf + 1.0);
                        float w = cover * areaNorm * hl;
                        nearSum += s.rgb * w;
                        nearW += w;
                        nearHits += cover * saturate(-s.a * 0.35);
                    }
                }
            }
        }
    }

    vec3 farRGB = (farW > 1.0e-5) ? (farSum / farW) : center.rgb;
    vec3 nearRGB = (nearW > 1.0e-5) ? (nearSum / nearW) : vec3(0.0);
    // Physical foreground coverage alpha: ramps smoothly as foreground samples cover the aperture disc.
    float nearAlpha = (nearRadiusHalf > 0.25) ? saturate(2.1 * nearHits / max(totalTaps, 1.0)) : 0.0;
    // Guarantee full coverage inside solid out-of-focus foreground interiors.
    if (centerCoC < -1.0) {
        nearAlpha = max(nearAlpha, smoothstep(0.5, 2.5, -centerCoC));
    }

    o_far  = vec4(farRGB, max(centerCoC, 0.0));
    o_near = vec4(nearRGB, nearAlpha);
}
