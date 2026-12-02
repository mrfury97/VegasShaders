// Modern PBR DOF Pass 2: 1/8-res Tile Max-CoC Reduce & Separable Dilate (RG16F).
// passMode 0: Reduce 4x4 half-res CoC block -> (tileMaxNearCoC, tileMaxAbsCoC)
// passMode 1: Dilate horizontal (+/- 2 tiles) so foreground bokeh bleeds cleanly over sharp background
// passMode 2: Dilate vertical   (+/- 2 tiles)
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "DepthOfFieldPbr.glsl"

layout(set = 1, binding = 0) uniform texture2D t_input;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_tile;

void main() {
    if (pc.passMode == 0u) {
        // Reduce 4x4 half-res texels into 1/8-res tile
        vec2 halfPx = pc.halfRes.zw;
        vec2 baseUV = (floor(gl_FragCoord.xy) * 4.0 + 0.5) * halfPx;
        float maxNear = 0.0;
        float maxAbs = 0.0;
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
                vec2 suv = clamp(baseUV + vec2(float(x), float(y)) * halfPx, vec2(0.0), vec2(1.0));
                vec4 c = textureLod(sampler2D(t_input, PBR_POINT), suv, 0.0);
                maxNear = max(maxNear, c.x);
                maxAbs  = max(maxAbs,  c.w);
            }
        }
        o_tile = vec4(maxNear, maxAbs, 0.0, 1.0);
        return;
    }

    // Separable 5-tap dilation (+/- 2 tiles covers up to 16 half-res px = 32 full-res px foreground bleed)
    vec2 tileRes = max(floor((pc.halfRes.xy + 3.0) * 0.25), vec2(1.0));
    vec2 stepUV = (pc.passMode == 1u) ? vec2(1.0 / tileRes.x, 0.0) : vec2(0.0, 1.0 / tileRes.y);
    float maxNear = 0.0;
    float maxAbs = 0.0;
    for (int i = -2; i <= 2; i++) {
        vec2 suv = clamp(uv + stepUV * float(i), vec2(0.0), vec2(1.0));
        vec2 t = textureLod(sampler2D(t_input, PBR_POINT), suv, 0.0).xy;
        maxNear = max(maxNear, t.x);
        maxAbs  = max(maxAbs,  t.y);
    }
    o_tile = vec4(maxNear, maxAbs, 0.0, 1.0);
}
