#include <algorithm>
#include <cmath>

#include "DepthOfField.h"
#include "../../core/DxvkCompute.h"	// UNOFFICIAL 2026-10-25 (NVR DXVK)
#include "../../core/RenderRect.h"	// UNOFFICIAL 2026-12-03 RenderScale rect for raw depth textures

void DepthOfFieldEffect::UpdateConstants() {
	if (!ModernWanted()) TheShaderManager->avglumaRequired = true;

	// the settings group for the camera that is active: vanity, first person, otherwise third person
	const ValuesStruct* view = &Settings.FirstPerson;
	if (TheCameraManager->IsVanity())
		view = &Settings.VanityView;
	else if (!TheCameraManager->IsFirstPerson())
		view = &Settings.ThirdPerson;

	const auto& game = TheShaderManager->GameState;
	const bool dialog = game.isDialog;

	// the mode can switch the effect off for the current situation
	bool suppressed = false;
	switch (view->Mode) {
	case 1: suppressed = dialog; break;
	case 2: suppressed = !dialog; break;
	case 3: case 4: suppressed = true; break;	// (2026-11-05) Oblivion's persuasion tests: New Vegas has no persuasion menu, so always off
	}
	const int active = suppressed ? 0 : (int)view->Enabled;

	Constants.Enabled = active;

	const float distantStrength = (view->DistantBlur != 0.0f && view->DistantBlurStrength > 0.0f) ? view->DistantBlurStrength : 0.0f;
	Constants.Blur = D3DXVECTOR4(distantStrength, view->DistantBlurStartRange, view->DistantBlurEndRange, view->BaseBlurRadius);
	Constants.Data = D3DXVECTOR4(view->focusDistance * active, view->Radius, view->DiameterRange, view->NearBlurCutOff);
	// UNOFFICIAL 2026-11-01 JitterFix ([Shaders.DepthOfField.Status])
	const D3DXVECTOR2 jitter = JitterFix && TheShaderManager->Effects.TAA ? TheShaderManager->Effects.TAA->PostResolveDepthJitterUV() : D3DXVECTOR2(0.0f, 0.0f);
	Constants.Jitter = D3DXVECTOR4(jitter.x, jitter.y, 0.0f, 0.0f);
}

// One camera group of the settings file. The setting named BlurFallOff feeds focusDistance.
static void ReadDofView(const char* section, DepthOfFieldEffect::ValuesStruct& out) {
	SettingManager* cfg = TheSettingManager;
	out.DistantBlur = cfg->GetSettingF(section, "DistantBlur");
	SettingManager::Configuration::ConfigNode strengthNode;
	const float strength = cfg->Config.FillNode(&strengthNode, section, "DistantBlurStrength") ? strengthNode.FloatValue : 1.0f;
	out.DistantBlurStrength = max(0.0f, min(strength, 4.0f));
	out.DistantBlurStartRange = cfg->GetSettingF(section, "DistantBlurStartRange");
	out.DistantBlurEndRange = cfg->GetSettingF(section, "DistantBlurEndRange");
	out.BaseBlurRadius = cfg->GetSettingF(section, "BaseBlurRadius");
	out.focusDistance = cfg->GetSettingF(section, "BlurFallOff");
	out.Radius = cfg->GetSettingF(section, "Radius");
	out.DiameterRange = cfg->GetSettingF(section, "DiameterRange");
	out.NearBlurCutOff = cfg->GetSettingF(section, "NearBlurCutOff");
	out.Mode = cfg->GetSettingI(section, "Mode");
	out.Enabled = cfg->GetSettingI(section, "Enabled");
}

static float ReadOptFloat(const char* section, const char* key, float fallback, float lo, float hi) {
	SettingManager::Configuration::ConfigNode node;
	const float v = TheSettingManager->Config.FillNode(&node, section, key) ? node.FloatValue : fallback;
	return std::clamp(v, lo, hi);
}

static int ReadOptInt(const char* section, const char* key, int fallback, int lo, int hi) {
	SettingManager::Configuration::ConfigNode node;
	const int v = TheSettingManager->Config.FillNode(&node, section, key) ? node.IntValue : fallback;
	return std::clamp(v, lo, hi);
}

static bool ReadOptBool(const char* section, const char* key, bool fallback) {
	SettingManager::Configuration::ConfigNode node;
	return TheSettingManager->Config.FillNode(&node, section, key) ? node.BoolValue : fallback;
}

void DepthOfFieldEffect::UpdateSettings() {
	JitterFix = ReadOptBool("Shaders.DepthOfField.Status", "JitterFix", true);
	ReadDofView("Shaders.DepthOfField.FirstPersonView", Settings.FirstPerson);
	ReadDofView("Shaders.DepthOfField.ThirdPersonView", Settings.ThirdPerson);
	ReadDofView("Shaders.DepthOfField.VanityView", Settings.VanityView);

	// UNOFFICIAL 2026-12-03: Modern Physically Based DOF ([Shaders.DepthOfField.Modern]).
	const char* mod = "Shaders.DepthOfField.Modern";
	Modern.Enabled = ReadOptBool(mod, "Enabled", true);
	Modern.Quality = ReadOptInt(mod, "Quality", 1, 0, 2);
	Modern.FocalLength = ReadOptFloat(mod, "FocalLength", 50.0f, 18.0f, 200.0f);
	Modern.Aperture = ReadOptFloat(mod, "Aperture", 2.8f, 1.0f, 16.0f);
	Modern.MaxBlur = ReadOptFloat(mod, "MaxBlur", 16.0f, 4.0f, 40.0f);
	Modern.FocusSpeed = ReadOptFloat(mod, "FocusSpeed", 0.35f, 0.02f, 2.0f);
	Modern.NearBlur = ReadOptFloat(mod, "NearBlur", 0.65f, 0.0f, 2.0f);
	Modern.FarBlur = ReadOptFloat(mod, "FarBlur", 1.0f, 0.0f, 2.0f);
	const int blades = ReadOptInt(mod, "BokehBlades", 6, 0, 9);
	Modern.BokehBlades = (blades == 0) ? 0 : std::clamp(blades, 5, 9);
	Modern.BokehHighlight = ReadOptFloat(mod, "BokehHighlight", 0.85f, 0.0f, 2.0f);
	Modern.CatEye = ReadOptFloat(mod, "CatEye", 0.35f, 0.0f, 1.0f);
	Modern.ManualFocus = ReadOptFloat(mod, "ManualFocus", 0.0f, 0.0f, 500.0f);
	Modern.WeaponBlur = ReadOptFloat(mod, "WeaponBlur", 0.0f, 0.0f, 1.0f);
	Modern.AdsWeaponBlur = ReadOptFloat(mod, "AdsWeaponBlur", 0.55f, 0.0f, 1.0f);
	Modern.AdsClearRadius = ReadOptFloat(mod, "AdsClearRadius", 0.14f, 0.05f, 0.35f);
	Modern.AdsApertureScale = ReadOptFloat(mod, "AdsApertureScale", 0.75f, 0.35f, 2.0f);
	Modern.PipBoyBlur = ReadOptFloat(mod, "PipBoyBlur", 1.0f, 0.0f, 2.0f);
	Modern.PipBoyFocus = ReadOptFloat(mod, "PipBoyFocus", 0.55f, 0.25f, 2.0f);
	Modern.DialogueAperture = ReadOptFloat(mod, "DialogueAperture", 2.0f, 1.0f, 16.0f);
	Modern.DebugView = ReadOptInt(mod, "DebugView", 0, 0, 1);

	// UNOFFICIAL 2026-10-26 (NVR DXVK, fork-only): see DepthOfField.h BokehStruct.
	Bokeh.Bokeh = TheSettingManager->GetSettingI("Shaders.DepthOfField.Bokeh", "Bokeh") != 0;
	Bokeh.BokehShape = TheSettingManager->GetSettingI("Shaders.DepthOfField.Bokeh", "BokehShape");
	if (Bokeh.BokehShape != 0) Bokeh.BokehShape = max(5, min(Bokeh.BokehShape, 8));
	Bokeh.BokehThreshold = max(0.0f, min(TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehThreshold"), 0.99f));
	Bokeh.BokehIntensity = max(0.0f, min(TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehIntensity"), 10.0f));
	Bokeh.BokehSize = max(1.0f, min(TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehSize"), 64.0f));
	Bokeh.BokehRotation = TheSettingManager->GetSettingF("Shaders.DepthOfField.Bokeh", "BokehRotation");
	Bokeh.BokehMaxSprites = max(256, min(TheSettingManager->GetSettingI("Shaders.DepthOfField.Bokeh", "BokehMaxSprites"), 16384));
}

bool DepthOfFieldEffect::PipBoyDofActive() const {
	if (!Modern.Enabled || pbrFailed || Modern.PipBoyBlur <= 0.001f) return false;
	const bool pipOpen = TheShaderManager->GameState.PipBoyIsOn || (InterfaceManager && InterfaceManager->IsPipBoyOpen());
	return pipOpen || pbrPipBoyBlend > 0.005f;
}

bool DepthOfFieldEffect::ModernWanted() const {
	return Modern.Enabled && !pbrFailed && DxvkCompute::Available() && !DxvkCompute::KeptOnD3D9(Name) &&
		(Constants.Enabled || PipBoyDofActive());
}

void DepthOfFieldEffect::ModernRelease() {
	DxvkCompute::Drop(pbrFocusPipe);
	DxvkCompute::Drop(pbrPrefilterPipe);
	DxvkCompute::Drop(pbrTilePipe);
	DxvkCompute::Drop(pbrGatherPipe);
	DxvkCompute::Drop(pbrFillPipe);
	DxvkCompute::Drop(pbrCombinePipe);
	for (int i = 0; i < 2; i++) {
		DxvkCompute::Drop(pbrFocusSurf[i]); DxvkCompute::Drop(pbrFocusTex[i]);
		DxvkCompute::Drop(pbrTileSurf[i]);  DxvkCompute::Drop(pbrTileTex[i]);
		DxvkCompute::Drop(pbrFarSurf[i]);   DxvkCompute::Drop(pbrFarTex[i]);
		DxvkCompute::Drop(pbrNearSurf[i]);  DxvkCompute::Drop(pbrNearTex[i]);
	}
	DxvkCompute::Drop(pbrPrefilterSurf); DxvkCompute::Drop(pbrPrefilterTex);
	DxvkCompute::Drop(pbrCoCSurf);       DxvkCompute::Drop(pbrCoCTex);
	pbrHalfW = pbrHalfH = pbrTileW = pbrTileH = 0;
}

void DepthOfFieldEffect::OnDeviceLost() {
	ModernRelease();
	pbrTried = false;
	pbrLastFrame = 0;
	pbrLastTime = -1.0;
	BokehRelease();
	bokehTried = false;
}

namespace {
	struct PbrDofPush {
		D3DXVECTOR4 res;        // 0
		D3DXVECTOR4 halfRes;    // 16
		D3DXVECTOR4 lens;       // 32
		D3DXVECTOR4 focus;      // 48
		D3DXVECTOR4 depthCfg;   // 64
		D3DXVECTOR4 jitter;     // 80
		D3DXVECTOR4 weapon;     // 96
		D3DXVECTOR4 pipboy;     // 112
		D3DXVECTOR4 bokeh;      // 128
		D3DXVECTOR4 distant;    // 144
		D3DXVECTOR4 worldRect;  // 160
		UInt32 linearIdx;       // 176
		UInt32 pointIdx;        // 180
		UInt32 passMode;        // 184
		UInt32 pad0;            // 188
	};
	static_assert(sizeof(PbrDofPush) == 192, "PbrDofPush must match DepthOfFieldPbr.glsl");

	static bool MakeRT(UINT w, UINT h, D3DFORMAT fmt, IDirect3DTexture9*& tex, IDirect3DSurface9*& surf) {
		if (FAILED(TheRenderManager->device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &tex, NULL))) {
			tex = nullptr; surf = nullptr; return false;
		}
		if (FAILED(tex->GetSurfaceLevel(0, &surf))) {
			tex->Release(); tex = nullptr; surf = nullptr; return false;
		}
		return true;
	}
}

bool DepthOfFieldEffect::ModernReady() {
	const UINT halfW = (TheRenderManager->width + 1) / 2;
	const UINT halfH = (TheRenderManager->height + 1) / 2;
	const UINT tileW = (halfW + 3) / 4;
	const UINT tileH = (halfH + 3) / 4;
	if (!halfW || !halfH || !tileW || !tileH) return false;

	auto makeTargets = [&]() -> bool {
		bool ok = true;
		for (int i = 0; i < 2; i++) {
			ok = ok && MakeRT(1, 1, D3DFMT_G32R32F, pbrFocusTex[i], pbrFocusSurf[i]);
			ok = ok && MakeRT(tileW, tileH, D3DFMT_A16B16G16R16F, pbrTileTex[i], pbrTileSurf[i]);
			ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrFarTex[i], pbrFarSurf[i]);
			ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrNearTex[i], pbrNearSurf[i]);
		}
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrPrefilterTex, pbrPrefilterSurf);
		ok = ok && MakeRT(halfW, halfH, D3DFMT_A16B16G16R16F, pbrCoCTex, pbrCoCSurf);
		pbrHalfW = halfW; pbrHalfH = halfH; pbrTileW = tileW; pbrTileH = tileH;
		return ok;
	};

	if (pbrFocusPipe && pbrPrefilterPipe && pbrTilePipe && pbrGatherPipe && pbrFillPipe && pbrCombinePipe && pbrPrefilterSurf) {
		if (halfW == pbrHalfW && halfH == pbrHalfH) return true;
		for (int i = 0; i < 2; i++) {
			DxvkCompute::Drop(pbrFocusSurf[i]); DxvkCompute::Drop(pbrFocusTex[i]);
			DxvkCompute::Drop(pbrTileSurf[i]);  DxvkCompute::Drop(pbrTileTex[i]);
			DxvkCompute::Drop(pbrFarSurf[i]);   DxvkCompute::Drop(pbrFarTex[i]);
			DxvkCompute::Drop(pbrNearSurf[i]);  DxvkCompute::Drop(pbrNearTex[i]);
		}
		DxvkCompute::Drop(pbrPrefilterSurf); DxvkCompute::Drop(pbrPrefilterTex);
		DxvkCompute::Drop(pbrCoCSurf);       DxvkCompute::Drop(pbrCoCTex);
		if (makeTargets()) { pbrLastFrame = 0; return true; }
		ModernRelease();
		pbrFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: Modern PBR targets could not be resized (%ux%u); falling back to legacy DoF", halfW, halfH);
		return false;
	}

	if (pbrTried) return false;
	pbrTried = true;

	auto makePipe = [](const char* spv, UINT texCount, UINT targetCount) -> ID3D9NvrExtPipeline* {
		NVR_EXT_BINDING_DESC b[8] = {};
		for (UINT i = 0; i < texCount; i++) {
			b[i] = { 1, i, NVR_EXT_BIND_SAMPLED_IMAGE, i, NVR_EXT_VIEW_2D, FALSE, 0 };
		}
		b[texCount]     = { 0, 0, NVR_EXT_BIND_SAMPLER, 0, NVR_EXT_VIEW_2D, FALSE, 176 }; // linearIdx
		b[texCount + 1] = { 0, 0, NVR_EXT_BIND_SAMPLER, 1, NVR_EXT_VIEW_2D, FALSE, 180 }; // pointIdx
		return DxvkCompute::CreateGraphicsPipeline(spv, b, texCount + 2, sizeof(PbrDofPush), true, targetCount, NVR_EXT_BLEND_NONE, false);
	};

	pbrFocusPipe     = makePipe("DepthOfFieldPbrFocus",     2, 1);
	pbrPrefilterPipe = makePipe("DepthOfFieldPbrPrefilter", 4, 2);
	pbrTilePipe      = makePipe("DepthOfFieldPbrTile",      1, 1);
	pbrGatherPipe    = makePipe("DepthOfFieldPbrGather",    2, 2);
	pbrFillPipe      = makePipe("DepthOfFieldPbrFill",      2, 2);
	pbrCombinePipe   = makePipe("DepthOfFieldPbrCombine",   6, 1);

	if (!pbrFocusPipe || !pbrPrefilterPipe || !pbrTilePipe || !pbrGatherPipe || !pbrFillPipe || !pbrCombinePipe || !makeTargets()) {
		ModernRelease();
		pbrFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: Modern PBR pipeline unavailable (missing Compute\\DepthOfFieldPbr*.spv or DXVK fork); using legacy DoF");
		return false;
	}
	return true;
}

bool DepthOfFieldEffect::RenderModernPbr(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface) {
	if (!ModernReady()) return false;
	ID3D9NvrExt* ext = DxvkCompute::Extension();
	ID3D9NvrExtSampler* linearS = DxvkCompute::LinearClamp();
	ID3D9NvrExtSampler* pointS  = DxvkCompute::PointClamp();
	IDirect3DBaseTexture9* sourceTex = TheTextureManager->RenderedTexture;
	IDirect3DBaseTexture9* combinedDepth = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	IDirect3DBaseTexture9* worldDepth = TheTextureManager->DepthTexture;
	IDirect3DBaseTexture9* vmDepth = TheTextureManager->DepthTextureViewModel;
	if (!ext || !linearS || !pointS || !sourceTex || !combinedDepth || !worldDepth || !vmDepth) return false;

	const UINT nowFrame = TheFrameRateManager->FrameNumber;
	const double nowTime = TheFrameRateManager->Time;
	const float dt = (pbrLastTime >= 0.0) ? std::clamp((float)(nowTime - pbrLastTime), 0.001f, 0.25f) : 0.016f;
	const bool resetFocus = (pbrLastFrame == 0) || (nowFrame - pbrLastFrame > 4) || TheShaderManager->GameState.isCameraCut;
	pbrLastFrame = nowFrame;
	pbrLastTime = nowTime;

	// Track ADS blend with recoil hold (so firing while aiming doesn't pop weapon DOF off).
	const bool firstPerson = TheCameraManager->IsFirstPerson() && !TheCameraManager->IsVanity();
	const bool rawAiming = firstPerson && Player && Player->process && Player->IsAiming();
	if (rawAiming) pbrAimHoldUntil = nowTime + 0.18;
	const bool aiming = rawAiming || (firstPerson && nowTime < pbrAimHoldUntil);
	const float adsTarget = aiming ? 1.0f : 0.0f;
	pbrAdsBlend += (adsTarget - pbrAdsBlend) * (1.0f - expf(-dt * 12.0f));
	if (pbrAdsBlend < 0.001f && !aiming) pbrAdsBlend = 0.0f;
	if (pbrAdsBlend > 0.999f && aiming)  pbrAdsBlend = 1.0f;

	// Track Pip-Boy blend: snap to 1.0 immediately on open so vanilla paused Pip-Boy background snapshot
	// captures full background bokeh on frame 0; ease smoothly back to 0 when closing.
	const bool pipOpen = (TheShaderManager->GameState.PipBoyIsOn || (InterfaceManager && InterfaceManager->IsPipBoyOpen())) && Modern.PipBoyBlur > 0.001f;
	if (pipOpen) pbrPipBoyBlend = 1.0f;
	else {
		pbrPipBoyBlend *= expf(-dt * 10.0f);
		if (pbrPipBoyBlend < 0.002f) pbrPipBoyBlend = 0.0f;
	}

	const bool inDialog = TheShaderManager->GameState.isDialog;
	float effAperture = inDialog ? Modern.DialogueAperture : Modern.Aperture;
	if (!inDialog && pbrAdsBlend > 0.001f) effAperture *= (1.0f + (Modern.AdsApertureScale - 1.0f) * pbrAdsBlend);
	effAperture = std::clamp(effAperture, 0.7f, 22.0f);

	const float fullW = (float)TheRenderManager->width;
	const float fullH = (float)TheRenderManager->height;
	const float maxCoCScaled = Modern.MaxBlur * (fullH / 1080.0f);
	const float focusAlpha = 1.0f - expf(-dt / (std::max)(Modern.FocusSpeed, 0.01f));
	const float vmNearZ = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Constants.viewNearZ : 1.0f;

	// Raw DepthTexture / DepthTextureViewModel occupy the top-left sub-rect when RenderScale < 1.0 ran before upscale.
	float rawScaleX = 1.0f, rawScaleY = 1.0f;
	UINT rw = 0, rh = 0; D3DXVECTOR2 dummyJitter(0.0f, 0.0f);
	if (TAAEffect::WorldDrawnSmall(rw, rh, dummyJitter) && rw > 0 && rh > 0 && (rw < TheRenderManager->width || rh < TheRenderManager->height)) {
		rawScaleX = (float)rw / fullW;
		rawScaleY = (float)rh / fullH;
	}

	const bool distantOn = Constants.Blur.x > 0.001f;
	const float flags = (firstPerson ? 1.0f : 0.0f) + (distantOn ? 2.0f : 0.0f) + (resetFocus ? 4.0f : 0.0f);

	PbrDofPush push = {};
	push.res       = D3DXVECTOR4(fullW, fullH, 1.0f / fullW, 1.0f / fullH);
	push.halfRes   = D3DXVECTOR4((float)pbrHalfW, (float)pbrHalfH, 1.0f / (float)pbrHalfW, 1.0f / (float)pbrHalfH);
	push.lens      = D3DXVECTOR4(Modern.FocalLength * 0.001f, effAperture, 0.036f, maxCoCScaled);
	push.focus     = D3DXVECTOR4(focusAlpha, 0.25f, 250.0f, Modern.ManualFocus);
	push.depthCfg  = D3DXVECTOR4(TheRenderManager->CameraData.x, TheRenderManager->CameraData.y, vmNearZ, TheRenderManager->IsReversedDepth() ? 1.0f : 0.0f);
	push.jitter    = D3DXVECTOR4(Constants.Jitter.x, Constants.Jitter.y, Modern.NearBlur, Modern.FarBlur);
	push.weapon    = D3DXVECTOR4(Modern.WeaponBlur, pbrAdsBlend, Modern.AdsWeaponBlur, Modern.AdsClearRadius);
	push.pipboy    = D3DXVECTOR4(pbrPipBoyBlend, Modern.PipBoyBlur, Modern.PipBoyFocus, flags);
	push.bokeh     = D3DXVECTOR4((float)Modern.BokehBlades, Modern.BokehHighlight, Modern.CatEye, (float)Modern.Quality);
	push.distant   = D3DXVECTOR4(Constants.Blur.y, Constants.Blur.z, Constants.Blur.x, (float)(nowFrame & 63u));
	push.worldRect = D3DXVECTOR4(rawScaleX, rawScaleY, rawScaleX, rawScaleY);
	push.passMode  = 0;

	auto drawPass = [&](ID3D9NvrExtPipeline* pipe, IDirect3DSurface9* t0, IDirect3DSurface9* t1,
						IDirect3DBaseTexture9* const* texs, UINT texCount) -> bool {
		NVR_EXT_RESOURCE_BINDING res[8] = {};
		for (UINT i = 0; i < texCount; i++) res[i] = { i, NVR_EXT_BIND_SAMPLED_IMAGE, texs[i], 0, 0, 0, FALSE };
		res[texCount]     = { 0, NVR_EXT_BIND_SAMPLER, linearS, 0, 0, 0, FALSE };
		res[texCount + 1] = { 1, NVR_EXT_BIND_SAMPLER, pointS,  0, 0, 0, FALSE };
		DxvkCompute::PreLoad(res, texCount + 2);
		NVR_EXT_DRAW_DESC d = {};
		d.pPipeline = pipe;
		d.TargetCount = t1 ? 2u : 1u;
		d.Targets[0].pResource = t0;
		if (t1) d.Targets[1].pResource = t1;
		d.BindingCount = texCount + 2;
		d.pBindings = res;
		d.pPushData = &push;
		d.PushDataSize = sizeof(push);
		return SUCCEEDED(ext->Draw(&d));
	};

	static GpuTimer pbrTimer("  DoF Modern PBR (Vulkan)");
	GpuProfileScope gpu(pbrTimer, Device);

	// Pass 0: Smooth diopter autofocus on raw world depth (ignores 1st-person weapon/Pip-Boy).
	const int prevFocus = pbrFocusIdx;
	const int nextFocus = 1 - pbrFocusIdx;
	IDirect3DBaseTexture9* focusIn[] = { worldDepth, pbrFocusTex[prevFocus] };
	if (!drawPass(pbrFocusPipe, pbrFocusSurf[nextFocus], nullptr, focusIn, 2)) return false;
	pbrFocusIdx = nextFocus;

	// Pass 1: Signed CoC + Karis anti-flicker linear prefilter downsample (half-res, 2 MRTs).
	IDirect3DBaseTexture9* preIn[] = { sourceTex, combinedDepth, vmDepth, pbrFocusTex[pbrFocusIdx] };
	if (!drawPass(pbrPrefilterPipe, pbrPrefilterSurf, pbrCoCSurf, preIn, 4)) return false;

	// Pass 2: 1/8-res Tile Max-CoC reduce + separable H/V dilation for translucent foreground bleed.
	IDirect3DBaseTexture9* tileIn0[] = { pbrCoCTex };
	push.passMode = 0;
	if (!drawPass(pbrTilePipe, pbrTileSurf[0], nullptr, tileIn0, 1)) return false;
	IDirect3DBaseTexture9* tileIn1[] = { pbrTileTex[0] };
	push.passMode = 1;
	if (!drawPass(pbrTilePipe, pbrTileSurf[1], nullptr, tileIn1, 1)) return false;
	IDirect3DBaseTexture9* tileIn2[] = { pbrTileTex[1] };
	push.passMode = 2;
	if (!drawPass(pbrTilePipe, pbrTileSurf[0], nullptr, tileIn2, 1)) return false;

	// Pass 3: Separated Near & Far concentric polygonal/circular aperture bokeh gather (half-res, 2 MRTs).
	push.passMode = 0;
	IDirect3DBaseTexture9* gatherIn[] = { pbrPrefilterTex, pbrTileTex[0] };
	if (!drawPass(pbrGatherPipe, pbrFarSurf[0], pbrNearSurf[0], gatherIn, 2)) return false;

	// Pass 4: Post-gather 3x3 tent flood-fill (half-res, 2 MRTs).
	IDirect3DBaseTexture9* fillIn[] = { pbrFarTex[0], pbrNearTex[0] };
	if (!drawPass(pbrFillPipe, pbrFarSurf[1], pbrNearSurf[1], fillIn, 2)) return false;

	// Pass 5: Full-resolution physically based composite into FrameChain.
	push.passMode = (UInt32)Modern.DebugView;
	NVR_EXT_RESOURCE_BINDING combRes[] = {
		{ 0, NVR_EXT_BIND_SAMPLED_IMAGE, sourceTex,               0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_SAMPLED_IMAGE, pbrFarTex[1],            0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_SAMPLED_IMAGE, pbrNearTex[1],           0, 0, 0, FALSE },
		{ 3, NVR_EXT_BIND_SAMPLED_IMAGE, combinedDepth,           0, 0, 0, FALSE },
		{ 4, NVR_EXT_BIND_SAMPLED_IMAGE, vmDepth,                 0, 0, 0, FALSE },
		{ 5, NVR_EXT_BIND_SAMPLED_IMAGE, pbrFocusTex[pbrFocusIdx],0, 0, 0, FALSE },
		{ 0, NVR_EXT_BIND_SAMPLER,       linearS,                 0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_SAMPLER,       pointS,                  0, 0, 0, FALSE },
	};
	if (!ExtFullScreen(Device, RenderTarget, RenderedSurface, nullptr, pbrCombinePipe, combRes, _countof(combRes), &push, sizeof(push), true))
		return false;

	if (!pbrLogged) {
		pbrLogged = true;
		Logger::Log("UNOFFICIAL DepthOfField: Modern PBR DOF active (%ux%u half, %ux%u tiles, %.0f mm f/%.1f, quality %d, blades %d)",
			pbrHalfW, pbrHalfH, pbrTileW, pbrTileH, Modern.FocalLength, Modern.Aperture, Modern.Quality, Modern.BokehBlades);
	}
	return true;
}

// UNOFFICIAL 2026-10-26 (NVR DXVK, fork-only) & 2026-12-03 Modern PBR DOF:
// Route technique 0 to Modern PBR DOF when enabled (or legacy Bokeh Vulkan path), falling back cleanly on failure.
void DepthOfFieldEffect::Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (techniqueIndex == 0 && !ClearRenderTarget && Enabled && Effect && ShouldRender() && ModernWanted()) {
		if (RenderModernPbr(Device, RenderTarget, RenderedSurface)) {
			Device->SetRenderTarget(0, RenderTarget);
			return;
		}
	}
	if (techniqueIndex == 0 && BokehWanted() && !ExtFailed && !DxvkCompute::PassesOn() && DxvkCompute::Available() &&
		Enabled && Effect && ShouldRender() && ExtRender(Device, RenderTarget, RenderedSurface, techniqueIndex, ClearRenderTarget, SourceBuffer)) {
		Device->SetRenderTarget(0, RenderTarget);
		return;
	}
	EffectRecord::Render(Device, RenderTarget, RenderedSurface, techniqueIndex, ClearRenderTarget, SourceBuffer);
}

namespace {
	struct BokehPush {	// DepthOfFieldBokehScatter.comp's push block, 48 bytes
		UInt32 halfW, halfH, fullW, fullH, phase, maxSprites, shape, samplerIndex;
		float threshold, intensity, maxRadius, rotation;
	};
	const UINT BokehSpriteHeader = 16;	// uint count + 3 pad
}

void DepthOfFieldEffect::BokehRelease() {
	DxvkCompute::Drop(bokehScatter);
	DxvkCompute::Drop(bokehCombine);
	DxvkCompute::Drop(bokehResolve);
	DxvkCompute::Drop(bokehSprites);
	DxvkCompute::Drop(bokehAccum);
	DxvkCompute::Drop(bokehSurface);
	DxvkCompute::Drop(bokehTexture);
}

// The buffers and the resolve texture for the current size (half resolution) and sprite budget; false: not all made.
static bool MakeBokehTargets(UINT w, UINT h, UINT budget, ID3D9NvrExtBuffer*& sprites, ID3D9NvrExtBuffer*& accum, IDirect3DTexture9*& texture, IDirect3DSurface9*& surface) {
	sprites = DxvkCompute::CreateBuffer(16 + budget * 32, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "DoF bokeh sprites");	// count + 3 pad, 32-byte sprites
	accum = DxvkCompute::CreateBuffer(w * h * 12, NVR_EXT_BUFFER_STORAGE | NVR_EXT_BUFFER_TRANSFER_DST, "DoF bokeh accumulation");
	if (FAILED(TheRenderManager->device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &texture, NULL))) texture = nullptr;
	if (texture && FAILED(texture->GetSurfaceLevel(0, &surface))) surface = nullptr;
	return sprites && accum && texture && surface;
}

bool DepthOfFieldEffect::BokehReady() {
	const UINT w = (TheRenderManager->width + 1) / 2, h = (TheRenderManager->height + 1) / 2, budget = (UINT)Bokeh.BokehMaxSprites;
	if (bokehScatter && bokehCombine && bokehResolve && bokehSprites && bokehAccum && bokehSurface) {
		if (w == bokehW && h == bokehH && budget == bokehMax) return true;
		DxvkCompute::Drop(bokehSprites);	// resolution or sprite budget changed: new buffers and texture, same pipelines
		DxvkCompute::Drop(bokehAccum);
		DxvkCompute::Drop(bokehSurface);
		DxvkCompute::Drop(bokehTexture);
		bokehW = w; bokehH = h; bokehMax = budget;
		if (MakeBokehTargets(w, h, budget, bokehSprites, bokehAccum, bokehTexture, bokehSurface)) return true;
		BokehRelease();
		bokehFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: bokeh buffers could not be made (%ux%u); bokeh off for this session", w, h);
		return false;
	}
	if (bokehTried) return false;
	bokehTried = true;
	const NVR_EXT_BINDING_DESC scatterBindings[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_source
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_blur
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_depth
		{ 1, 3, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, TRUE,  0 },	// Sprites
		{ 1, 4, NVR_EXT_BIND_STORAGE_BUFFER, 1, NVR_EXT_VIEW_2D, TRUE,  0 },	// Accum
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 28 },	// samplerIndex at 28
	};
	const NVR_EXT_BINDING_DESC combineBindings[] = {
		{ 1, 0, NVR_EXT_BIND_SAMPLED_IMAGE,  0, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_rendered
		{ 1, 1, NVR_EXT_BIND_SAMPLED_IMAGE,  1, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_source
		{ 1, 2, NVR_EXT_BIND_SAMPLED_IMAGE,  2, NVR_EXT_VIEW_2D, FALSE, 0 },	// t_bokeh (the resolved sprites)
		{ 0, 0, NVR_EXT_BIND_SAMPLER,        0, NVR_EXT_VIEW_2D, FALSE, 208 },	// DofPush.samplerIndex
	};
	const NVR_EXT_BINDING_DESC resolveBindings[] = {
		{ 1, 0, NVR_EXT_BIND_STORAGE_BUFFER, 0, NVR_EXT_VIEW_2D, FALSE, 0 },	// Accum (read)
	};
	bokehScatter = DxvkCompute::CreatePipeline("DepthOfFieldBokehScatter", scatterBindings, _countof(scatterBindings), sizeof(BokehPush), true);
	bokehCombine = DxvkCompute::CreateGraphicsPipeline("DepthOfFieldCombineBokeh", combineBindings, _countof(combineBindings), 224, true);
	bokehResolve = DxvkCompute::CreateGraphicsPipeline("DepthOfFieldBokehResolve", resolveBindings, _countof(resolveBindings), 16, false);
	bokehW = w; bokehH = h; bokehMax = budget;
	const bool targets = MakeBokehTargets(w, h, budget, bokehSprites, bokehAccum, bokehTexture, bokehSurface);
	if (!bokehScatter || !bokehCombine || !bokehResolve || !targets) {
		BokehRelease();
		bokehFailed = true;
		Logger::Log("UNOFFICIAL DepthOfField: bokeh could not be set up (needs the Vegas Shaders DXVK fork and Compute\\DepthOfFieldBokehScatter.spv, DepthOfFieldBokehResolve.spv, DepthOfFieldCombineBokeh.spv); bokeh off for this session");
		return false;
	}
	Logger::Log("UNOFFICIAL DepthOfField: bokeh ready (%ux%u half resolution, up to %u sprites)", w, h, budget);
	return true;
}

bool DepthOfFieldEffect::BokehScatter(IDirect3DDevice9* Device, IDirect3DBaseTexture9* depth) {
	static GpuTimer bokehTimer("  DoF bokeh scatter (compute)");
	GpuProfileScope gpu(bokehTimer, Device);
	ID3D9NvrExt* ext = DxvkCompute::Extension();
	ID3D9NvrExtSampler* sampler = DxvkCompute::LinearClamp();
	IDirect3DBaseTexture9* source = TheTextureManager->SourceTexture;	// the image before the effect
	IDirect3DBaseTexture9* blur = TheTextureManager->RenderedTexture;	// the DoF pass's blur amounts, just drawn
	if (!ext || !sampler || !source || !blur || !depth) return false;

	BokehPush push = {};
	push.halfW = bokehW; push.halfH = bokehH;
	push.fullW = TheRenderManager->width; push.fullH = TheRenderManager->height;
	push.maxSprites = bokehMax;
	push.shape = (UInt32)Bokeh.BokehShape;
	push.threshold = Bokeh.BokehThreshold;
	push.intensity = Bokeh.BokehIntensity;
	push.maxRadius = Bokeh.BokehSize * (float)TheRenderManager->height / 1080.0f * 0.5f;
	push.rotation = Bokeh.BokehRotation * (float)D3DX_PI / 180.0f;

	NVR_EXT_RESOURCE_BINDING bindings[] = {
		{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  source,       0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  blur,         0, 0, 0, FALSE },
		{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  depth,        0, 0, 0, FALSE },
		{ 0, NVR_EXT_BIND_STORAGE_BUFFER, bokehSprites, 0, 0, 0, FALSE },
		{ 1, NVR_EXT_BIND_STORAGE_BUFFER, bokehAccum,   0, 0, 0, FALSE },
		{ 0, NVR_EXT_BIND_SAMPLER,        sampler,      0, 0, 0, FALSE },
	};
	NVR_EXT_DISPATCH_DESC dispatch = {};
	dispatch.pPipeline = bokehScatter;
	dispatch.BindingCount = _countof(bindings);
	dispatch.pBindings = bindings;
	dispatch.pPushData = &push;
	dispatch.PushDataSize = sizeof(push);

	DxvkCompute::PreLoad(bindings, _countof(bindings));	// UNOFFICIAL 2026-10-27 (merge with the alflicker fix): managed textures on the GPU
	HRESULT result = ext->ClearBuffer(bokehSprites, 0, BokehSpriteHeader, 0);
	if (SUCCEEDED(result)) result = ext->ClearBuffer(bokehAccum, 0, 0, 0);
	push.phase = 0;		// detect: one thread per half-resolution pixel
	dispatch.GroupsX = (bokehW + 15) / 16; dispatch.GroupsY = (bokehH + 15) / 16; dispatch.GroupsZ = 1;
	if (SUCCEEDED(result)) result = ext->Dispatch(&dispatch);
	push.phase = 1;		// splat: one group per sprite slot
	dispatch.GroupsX = bokehMax; dispatch.GroupsY = 1;
	if (SUCCEEDED(result)) result = ext->Dispatch(&dispatch);
	if (SUCCEEDED(result)) {
		// the sprite buffer into the half-resolution texture the bokeh Combine samples
		struct { UInt32 width, height, pad0, pad1; } resolvePush = { bokehW, bokehH, 0, 0 };
		NVR_EXT_RESOURCE_BINDING resolveResources[] = { { 0, NVR_EXT_BIND_STORAGE_BUFFER, bokehAccum, 0, 0, 0, FALSE } };
		NVR_EXT_DRAW_DESC draw = {};
		draw.pPipeline = bokehResolve;
		draw.TargetCount = 1;
		draw.Targets[0].pResource = bokehSurface;
		draw.BindingCount = _countof(resolveResources);
		draw.pBindings = resolveResources;
		draw.pPushData = &resolvePush;
		draw.PushDataSize = sizeof(resolvePush);
		result = ext->Draw(&draw);
	}
	if (FAILED(result)) {
		Logger::Log("UNOFFICIAL DepthOfField: bokeh dispatch failed (%08lX); bokeh off for this session", result);
		BokehRelease();
		bokehFailed = true;
		return false;
	}
	if (++bokehFrames == 1) Logger::Log("UNOFFICIAL DepthOfField: bokeh running (shape %d, threshold %.2f, size %.1f px at 1080p)", Bokeh.BokehShape, Bokeh.BokehThreshold, Bokeh.BokehSize);
	return true;
}

void DepthOfFieldEffect::RegisterConstants() {
	ShaderManager* sm = TheShaderManager;
	sm->RegisterConstant("TESR_DepthOfFieldBlur", &Constants.Blur);
	sm->RegisterConstant("TESR_DepthOfFieldData", &Constants.Data);
	sm->RegisterConstant("TESR_DepthOfFieldJitter", &Constants.Jitter);	// UNOFFICIAL 2026-11-01 JitterFix
}

bool DepthOfFieldEffect::ShouldRender() {
	if (Constants.Enabled || PipBoyDofActive()) return true;
	if (!Constants.Blur.x) return false;
	// UNOFFICIAL: distant blur only. Its pass (DistantOnly) leaves every pixel nearer than DistantBlurStartRange unchanged,
	// and nothing is drawn beyond the camera's far plane, so when the far plane is nearer than the blur start (interiors,
	// 30000 by default) the pass would only copy the image: skip it (~0.16 ms at 1440p).
	const float farZ = TheRenderManager->CameraData.y;
	const bool skip = farZ > 0.0f && farZ <= Constants.Blur.y;
	static int logged = -1;
	if (GpuTimer::Enabled && logged != (int)skip) {
		logged = skip;
		Logger::Log("UNOFFICIAL distant blur %s: camera far plane %.0f, blur starts at %.0f", skip ? "skipped (nothing that far)" : "runs", farZ, Constants.Blur.y);
	}
	return !skip;
};

// The push block of every legacy DepthOfField pass (DepthOfField.frag / DepthOfField.glsl).
struct DofPush {
	D3DXMATRIX viewTransform, projectionTransform;
	D3DXVECTOR4 reciprocalResolution, blur, data, cameraPosition, cameraData;
	UInt32 samplerIndex;
	float useBokeh;	// BokehBlur's useBokeh (1 or 0); the other passes ignore it
	UInt32 pad[2];
};
static_assert(sizeof(DofPush) == 224, "DofPush: DepthOfField.glsl's push block (BokehReady makes the bokeh Combine with 224)");

bool DepthOfFieldEffect::ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) {
	if (ClearRenderTarget) return false;
	DofPush push = {};
	push.viewTransform = TheRenderManager->viewMatrix;
	push.projectionTransform = TheRenderManager->projMatrix;
	push.reciprocalResolution = TheShaderManager->ShaderConst.ReciprocalResolution;
	push.blur = Constants.Blur;
	push.data = Constants.Data;
	push.cameraPosition = TheRenderManager->CameraPosition;
	push.cameraData = TheRenderManager->CameraData;
	memcpy(push.pad, &Constants.Jitter.x, sizeof(push.pad));	// UNOFFICIAL 2026-11-01 JitterFix (CombineBokeh overwrites it below)

	IDirect3DBaseTexture9* depth = TheShaderManager->Effects.CombineDepth ? TheShaderManager->Effects.CombineDepth->Textures.CombinedDepthTexture : nullptr;
	if (techniqueIndex == 1) {
		IDirect3DBaseTexture9* textures[] = { TheTextureManager->RenderedTexture, depth };
		return ExtTexturePass(Device, RenderTarget, RenderedSurface, SourceBuffer, extPass, "DepthOfField", textures, _countof(textures), &push, sizeof(push), 208);
	}
	if (techniqueIndex != 0) return false;

	// Technique 0: the chain must be the one this effect renders into, and TESR_SourceBuffer the image before it (as Render sets it up).
	if (!SourceBuffer || SourceBuffer == RenderTarget || SourceBuffer != TheTextureManager->SourceSurface || !TheTextureManager->SourceTexture) return false;
	FrameChain& chain = TheShaderManager->Chain;
	if (!chain.Owns(RenderTarget, RenderedSurface)) return false;
	IDirect3DBaseTexture9* avgLuma = TheShaderManager->Effects.AvgLuma ? TheShaderManager->Effects.AvgLuma->Textures.AvgLumaTexture : nullptr;
	if (!depth || !avgLuma) return false;

	auto make = [](ExtPass& pass, const char* spvName, UINT textureCount) {
		if (pass.Tried) return;
		pass.Tried = true;
		NVR_EXT_BINDING_DESC bindings[3] = {};
		for (UINT i = 0; i < textureCount; i++) {
			bindings[i].Set = 1; bindings[i].Binding = i; bindings[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; bindings[i].Slot = i; bindings[i].ViewType = NVR_EXT_VIEW_2D;
		}
		bindings[textureCount].Type = NVR_EXT_BIND_SAMPLER; bindings[textureCount].Slot = 0; bindings[textureCount].PushOffset = 208;
		pass.Pipeline = DxvkCompute::CreateGraphicsPipeline(spvName, bindings, textureCount + 1, sizeof(DofPush), true);
	};
	make(extFocus, "DepthOfFieldFocus", 2);
	make(extMosaic, "DepthOfFieldMosaic", 2);
	make(extBokeh, "DepthOfFieldBokeh", 1);
	make(extCombine, "DepthOfFieldCombine", 2);
	ID3D9NvrExtSampler* sampler = DxvkCompute::LinearClamp();
	if (!extFocus.Pipeline || !extMosaic.Pipeline || !extBokeh.Pipeline || !extCombine.Pipeline || !sampler) return false;

	auto draw = [&](ExtPass& pass, IDirect3DBaseTexture9* const* textures, UINT textureCount, IDirect3DSurface9* source, bool lastPass, float useBokeh) {
		push.useBokeh = useBokeh;
		NVR_EXT_RESOURCE_BINDING resources[3] = {};
		for (UINT i = 0; i < textureCount; i++) { resources[i].Slot = i; resources[i].Type = NVR_EXT_BIND_SAMPLED_IMAGE; resources[i].pResource = textures[i]; }
		resources[textureCount].Slot = 0; resources[textureCount].Type = NVR_EXT_BIND_SAMPLER; resources[textureCount].pResource = sampler;
		return ExtFullScreen(Device, RenderTarget, TheTextureManager->RenderedSurface, source, pass.Pipeline, resources, textureCount + 1, &push, sizeof(push), lastPass);
	};

	IDirect3DBaseTexture9* focusTextures[] = { depth, avgLuma };
	if (!draw(extFocus, focusTextures, 2, SourceBuffer, false, 0.0f)) return false;

	const bool bokeh = BokehWanted() && BokehReady() && BokehScatter(Device, depth);

	IDirect3DBaseTexture9* mosaicTextures[] = { TheTextureManager->RenderedTexture, TheTextureManager->SourceTexture };
	if (!draw(extMosaic, mosaicTextures, 2, nullptr, false, 0.0f)) return true;
	const float bokehPasses[] = { 1.0f, 1.0f, 0.0f };
	for (float useBokeh : bokehPasses) {
		IDirect3DBaseTexture9* bokehTextures[] = { TheTextureManager->RenderedTexture };
		if (!draw(extBokeh, bokehTextures, 1, nullptr, false, useBokeh)) return true;
	}
	IDirect3DBaseTexture9* combineTextures[] = { TheTextureManager->RenderedTexture, TheTextureManager->SourceTexture };
	if (bokeh) {
		push.useBokeh = 0.0f;
		push.pad[0] = bokehW; push.pad[1] = bokehH;
		NVR_EXT_RESOURCE_BINDING resources[] = {
			{ 0, NVR_EXT_BIND_SAMPLED_IMAGE,  combineTextures[0], 0, 0, 0, FALSE },
			{ 1, NVR_EXT_BIND_SAMPLED_IMAGE,  combineTextures[1], 0, 0, 0, FALSE },
			{ 2, NVR_EXT_BIND_SAMPLED_IMAGE,  bokehTexture,       0, 0, 0, FALSE },
			{ 0, NVR_EXT_BIND_SAMPLER,        sampler,            0, 0, 0, FALSE },
		};
		ExtFullScreen(Device, RenderTarget, TheTextureManager->RenderedSurface, nullptr, bokehCombine, resources, _countof(resources), &push, sizeof(push), true);
		return true;
	}
	draw(extCombine, combineTextures, 2, nullptr, true, 0.0f);
	return true;
}
