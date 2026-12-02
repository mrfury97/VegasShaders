// Modern PBR DOF Pass 4: Post-Gather 3x3 Tent Flood-Fill Filter (half-res, 2 MRTs).
// Eliminates ring undersampling on large bokeh radii without softening sharp focus boundaries.
#version 450
#extension GL_GOOGLE_include_directive : enable
#include "DepthOfFieldPbr.glsl"

layout(set = 1, binding = 0) uniform texture2D t_farIn;
layout(set = 1, binding = 1) uniform texture2D t_nearIn;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o_far;
layout(location = 1) out vec4 o_near;

void main() {
    vec2 px = pc.halfRes.zw;
    vec4 fCenter = textureLod(sampler2D(t_farIn,  PBR_POINT), uv, 0.0);
    vec4 nCenter = textureLod(sampler2D(t_nearIn, PBR_POINT), uv, 0.0);

    // 3x3 tent filter (Jimenez 2014 flood-fill): weighted by CoC agreement for far, premultiplied for near.
    vec3 fSum = vec3(0.0);
    float fW = 0.0;
    vec3 nSum = vec3(0.0);
    float nA = 0.0;
    float nW = 0.0;

    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            float tw = (x == 0 && y == 0) ? 4.0 : ((x == 0 || y == 0) ? 2.0 : 1.0);
            vec2 suv = clamp(uv + vec2(float(x), float(y)) * px, vec2(0.0), vec2(1.0));

            vec4 f = textureLod(sampler2D(t_farIn, PBR_LINEAR), suv, 0.0);
            float cocDiff = abs(f.a - fCenter.a);
            float fw = tw * exp(-cocDiff / max(fCenter.a * 0.35 + 0.5, 0.5));
            fSum += f.rgb * fw;
            fW += fw;

            vec4 n = textureLod(sampler2D(t_nearIn, PBR_LINEAR), suv, 0.0);
            nSum += n.rgb * n.a * tw;
            nA += n.a * tw;
            nW += tw;
        }
    }

    vec3 outFar = (fCenter.a > 0.35 && fW > 1.0e-5) ? (fSum / fW) : fCenter.rgb;
    float outNearA = nA / max(nW, 1.0e-5);
    vec3 outNear = (nA > 1.0e-4) ? (nSum / nA) : nCenter.rgb;

    o_far  = vec4(outFar, fCenter.a);
    o_near = vec4(outNear, outNearA);
}
