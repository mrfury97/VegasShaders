// Modern Physically Based Depth of Field (2026-12-03, Vegas Shaders DXVK Vulkan passes).
// Shared push constants, thin-lens optical Circle of Confusion (CoC), viewmodel / ADS / Pip-Boy masks,
// and aperture diaphragm shaping used by DepthOfFieldPbr{Focus,Prefilter,Tile,Gather,Fill,Combine}.frag.
#include "Common.glsl"

layout(push_constant) uniform Push {
    vec4 res;         // 0:   xy = full resolution (W, H), zw = inv full res (1/W, 1/H)
    vec4 halfRes;     // 16:  xy = half resolution (hW, hH), zw = inv half res (1/hW, 1/hH)
    vec4 lens;        // 32:  x = focal length (m), y = effective aperture f-stop, z = sensor width (m, 0.036), w = max CoC (full-res px)
    vec4 focus;       // 48:  x = diopter smooth alpha (1 - exp(-dt/speed)), y = min focus (m), z = max focus (m), w = manual focus (m, <=0 auto)
    vec4 depthCfg;    // 64:  x = world nearZ (units), y = farZ (units), z = viewmodel nearZ (units), w = reversedDepth (1 or 0)
    vec4 jitter;      // 80:  xy = post-resolve depth jitter UV, z = near blur scale, w = far blur scale
    vec4 weapon;      // 96:  x = hip-fire WeaponBlur (0..1), y = adsBlend (0..1), z = AdsWeaponBlur (0..1), w = AdsClearRadius (0.05..0.35)
    vec4 pipboy;      // 112: x = pipboyBlend (0..1), y = PipBoyBlur (0..2), z = pipboyFocus (m), w = flags (bit0=firstPerson, bit1=distantBlur, bit2=resetFocus)
    vec4 bokeh;       // 128: x = blades (0=circle, 5..9=poly), y = highlight boost (0..2), z = cat's-eye (0..1), w = quality (0=low, 1=med, 2=high)
    vec4 distant;     // 144: x = distantStart (units), y = distantEnd (units), z = distantStrength (0..4), w = frame index
    vec4 worldRect;   // 160: xy = raw world depth active rect scale, zw = raw viewmodel depth active rect scale
    uint linearIdx;   // 176: LINEAR / CLAMP sampler heap index
    uint pointIdx;    // 180: POINT / CLAMP sampler heap index
    uint passMode;    // 184: Tile pass mode (0=reduce, 1=dilateH, 2=dilateV) / DebugView (0=off, 1=CoC, 2=Focus, 3=Near/Far)
    uint pad0;        // 188
} pc;

#define PBR_LINEAR NVR_SAMPLER(pc.linearIdx)
#define PBR_POINT  NVR_SAMPLER(pc.pointIdx)

const float UnitsPerMeter = 70.0;
const float MetersPerUnit = 1.0 / 70.0;

bool FlagFirstPerson() { return mod(floor(pc.pipboy.w + 0.1), 2.0) > 0.5; }
bool FlagDistantBlur() { return mod(floor(pc.pipboy.w * 0.5 + 0.1), 2.0) > 0.5; }
bool FlagResetFocus()  { return mod(floor(pc.pipboy.w * 0.25 + 0.1), 2.0) > 0.5; }

float PbrViewZFromRaw(float raw, float nearZ, float farZ) {
    float span = farZ - nearZ;
    float vz = pc.depthCfg.w > 0.5
        ? (nearZ * farZ / max(nearZ + raw * span, 1.0e-6))
        : (nearZ * farZ / max(farZ - raw * span, 1.0e-6));
    return clamp(vz, nearZ, farZ);
}

bool PbrIsViewModelRaw(float vmRaw) {
    return pc.depthCfg.w > 0.5 ? (vmRaw > 0.0) : (vmRaw < 0.99999);
}

// Reconstruct linear world depth (game units) from CombineDepth (full-res R32F) and raw ViewModel depth (INTZ).
void PbrSampleDepth(texture2D t_combinedDepth, texture2D t_vmDepth, vec2 uv,
                    out float depthUnits, out bool isVm, out float vmUnits) {
    vec2 duv = clamp(uv - pc.jitter.xy, vec2(0.0), vec2(1.0));
    depthUnits = textureLod(sampler2D(t_combinedDepth, PBR_POINT), duv, 0.0).x * pc.depthCfg.y;
    vec2 vuv = clamp(duv * pc.worldRect.zw, vec2(0.0), max(pc.worldRect.zw, vec2(1.0e-4)));
    float vmRaw = textureLod(sampler2D(t_vmDepth, PBR_POINT), vuv, 0.0).x;
    isVm = PbrIsViewModelRaw(vmRaw);
    vmUnits = isVm ? PbrViewZFromRaw(vmRaw, max(pc.depthCfg.z, 1.0e-3), pc.depthCfg.y) : pc.depthCfg.y;
}

// Signed optical Circle of Confusion in full-resolution pixels:
//   coc < 0: foreground (near-field, closer than focus plane)
//   coc > 0: background (far-field, farther than focus plane)
//   coc = 0: in-focus / sharp
float PbrComputeSignedCoC(vec2 uv, float depthUnits, bool isVm, float vmUnits, float focusMeters) {
    float f = pc.lens.x;                        // focal length (m)
    float N = max(pc.lens.y, 0.7);              // f-number
    float maxCoC = max(pc.lens.w, 1.0);
    float pipBlend = saturate(pc.pipboy.x);

    // 1. Pip-Boy open: keep 3D Pip-Boy & arm 100% sharp; blur world behind at arm's length.
    if (pipBlend > 0.001 && isVm) {
        return 0.0;
    }

    float effFocus = mix(focusMeters, pc.pipboy.z, pipBlend);
    float S1 = max(effFocus, f + 0.05);

    // 2. First-person weapon & hands (non-Pip-Boy):
    //    - Hip-fire: WeaponBlur = 0 keeps weapon tack-sharp; >0 applies scaled physical near CoC.
    //    - ADS: AdsWeaponBlur softly blurs rear receiver & peripheral gun housing while AdsClearRadius
    //      protects the center front sight / red-dot sight picture so aiming stays crystal clear.
    if (isVm && FlagFirstPerson()) {
        float ads = saturate(pc.weapon.y);
        float wBlur = mix(pc.weapon.x, pc.weapon.z, ads);
        if (wBlur <= 0.001) return 0.0;

        float vmMeters = max(vmUnits * MetersPerUnit, 0.05);
        float cocM = (f * f / max(N * (S1 - f), 1.0e-5)) * ((vmMeters - S1) / vmMeters);
        float cocPx = (cocM / max(pc.lens.z, 0.001)) * pc.res.x;
        // Weapons are foreground objects; only apply near-field blur (never background-blur a weapon).
        cocPx = min(cocPx, 0.0) * wBlur * max(pc.jitter.z, 0.01);

        if (ads > 0.001) {
            float aspect = pc.res.x * pc.res.w;
            float centerDist = length((uv - vec2(0.5)) * vec2(aspect, 1.0));
            float clearR = max(pc.weapon.w, 0.02);
            float sightGuard = smoothstep(clearR * 0.55, clearR * 1.45, centerDist);
            // Keep the front sight / reticle crisp in the center during ADS while receiver blurs naturally.
            cocPx *= mix(1.0, sightGuard, ads);
        }
        return clamp(cocPx, -maxCoC, 0.0);
    }

    // 3. World pixel: exact thin-lens optical CoC.
    float pixelMeters = max(depthUnits * MetersPerUnit, 0.05);
    float cocM = (f * f / max(N * (S1 - f), 1.0e-5)) * ((pixelMeters - S1) / pixelMeters);
    float cocPx = (cocM / max(pc.lens.z, 0.001)) * pc.res.x;

    // Scale near and far fields independently; apply Pip-Boy background strength when Pip-Boy is open.
    float farMul = mix(pc.jitter.w, pc.jitter.w * pc.pipboy.y, pipBlend);
    float nearMul = mix(pc.jitter.z, pc.jitter.z * pc.pipboy.y, pipBlend);
    cocPx *= (cocPx < 0.0) ? nearMul : farMul;

    // Optional DistantBlur floor for far terrain/LOD (skips sky pixels at farZ).
    if (FlagDistantBlur() && pc.distant.z > 0.001 && depthUnits < pc.depthCfg.y * 0.995) {
        float distT = saturate((depthUnits - pc.distant.x) / max(pc.distant.y - pc.distant.x, 1.0));
        float distCoC = distT * distT * 3.5 * pc.distant.z * (pc.res.y / 1080.0);
        cocPx = max(cocPx, distCoC);
    }

    return clamp(cocPx, -maxCoC, maxCoC);
}

// Karis reversible luma weight for firefly-free HDR linear prefiltering & gathering.
float PbrKarisWeight(vec3 lin) {
    return 1.0 / (1.0 + luma(max(lin, vec3(0.0))));
}

// Interleaved Gradient Noise (Jimenez 2014) in [0, 1).
float PbrIGN(vec2 pixel) {
    pixel += mod(pc.distant.w, 64.0) * 5.588238;
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// Map concentric disk point (r in [0,1], theta in [0, 2*pi)) to polygonal diaphragm if blades >= 5,
// plus optional optical cat's-eye vignetting near screen corners.
vec2 PbrApertureOffset(float r, float theta, vec2 uv) {
    float rad = r;
    float blades = pc.bokeh.x;
    if (blades >= 4.5) {
        float sector = 6.283185307 / blades;
        float halfSector = 0.5 * sector;
        float a = mod(theta, sector) - halfSector;
        float polyScale = cos(halfSector) / max(cos(a), 0.25);
        rad *= mix(1.0, polyScale, 0.85);
    }
    vec2 dir = vec2(cos(theta), sin(theta)) * rad;
    // Optical cat's-eye vignetting: subtly squeeze outer-edge aperture discs along the radial screen vector.
    float catEye = pc.bokeh.z;
    if (catEye > 0.001) {
        vec2 fromCenter = (uv - vec2(0.5)) * 2.0;
        float dist = length(fromCenter);
        if (dist > 0.05) {
            vec2 radAxis = fromCenter / dist;
            float squeeze = 1.0 - catEye * 0.42 * saturate(dist * dist);
            float proj = dot(dir, radAxis);
            dir += radAxis * (proj * (squeeze - 1.0));
        }
    }
    return dir;
}
