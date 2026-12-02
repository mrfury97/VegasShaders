#pragma once

class DepthOfFieldEffect : public EffectRecord
{
public:
	DepthOfFieldEffect() : EffectRecord("DepthOfField") {};

	struct ValuesStruct {
		float DistantBlur, DistantBlurStrength = 1.0f, DistantBlurStartRange, DistantBlurEndRange, BaseBlurRadius;
		float focusDistance, Radius, DiameterRange, NearBlurCutOff;
		int Mode;
		bool Enabled;
	};

	struct DepthOfFieldSettingsStruct {
		ValuesStruct	FirstPerson, ThirdPerson, VanityView;
	};
	DepthOfFieldSettingsStruct Settings;
	bool	JitterFix = true;	// UNOFFICIAL 2026-11-01 [Shaders.DepthOfField.Status] JitterFix

	// UNOFFICIAL 2026-12-03: Modern Physically Based Depth of Field (thin-lens CoC, smooth diopter
	// autofocus on world depth, separated near/far aperture bokeh, Pip-Boy DOF, and Weapon/ADS DOF).
	struct ModernStruct {
		bool	Enabled = true;
		int		Quality = 1;			// 0 = Low (19 taps), 1 = Medium (37 taps), 2 = High (61 taps)
		float	FocalLength = 50.0f;	// mm (18..200)
		float	Aperture = 2.8f;		// f-stop (1.0..16.0)
		float	MaxBlur = 16.0f;		// max bokeh radius in full-res px at 1080p (4..40)
		float	FocusSpeed = 0.35f;		// diopter autofocus transition time in seconds (0.02..2.0)
		float	NearBlur = 0.65f;		// foreground blur multiplier (0..2)
		float	FarBlur = 1.0f;			// background blur multiplier (0..2)
		int		BokehBlades = 6;		// 0 = circular, 5..9 = polygonal aperture blades
		float	BokehHighlight = 0.85f;	// HDR bokeh highlight boost (0..2)
		float	CatEye = 0.35f;			// optical cat's-eye corner vignetting (0..1)
		float	ManualFocus = 0.0f;		// 0 = autofocus; > 0 locks focus at this distance in metres
		float	WeaponBlur = 0.0f;		// hip-fire weapon near-field blur (0 = sharp gun, 0..1)
		float	AdsWeaponBlur = 0.55f;	// ADS rear receiver / peripheral gun near-field blur (0..1)
		float	AdsClearRadius = 0.14f;	// screen-height radius around center keeping sights/reticle crisp in ADS
		float	AdsApertureScale = 0.75f; // aperture f-stop multiplier while aiming (<1 = shallower cinematic ADS focus)
		float	PipBoyBlur = 1.0f;		// world background bokeh strength while Pip-Boy is open (0..2; Pip-Boy stays sharp)
		float	PipBoyFocus = 0.55f;	// arm's-length focus distance in metres while Pip-Boy is open (0.25..2.0)
		float	DialogueAperture = 2.0f;// aperture f-stop during NPC dialogue (1.0..16.0)
		int		DebugView = 0;			// 0 = off, 1 = signed CoC (cyan near, green focus, orange far)
	};
	ModernStruct	Modern;

	struct DepthOfFieldStruct {
		bool			Enabled;
		D3DXVECTOR4		Blur, Data;
		D3DXVECTOR4		Jitter;		// UNOFFICIAL 2026-11-01 JitterFix: xy the depth's jitter after the resolve (TAAEffect::PostResolveDepthJitterUV)
	};
	DepthOfFieldStruct	Constants;

	void	UpdateConstants(), RegisterConstants(), UpdateSettings();
	bool	ShouldRender();
	bool	PipBoyDofActive() const;
	void	OnDeviceLost();
	// UNOFFICIAL 2026-10-25 (NVR DXVK): technique DistantBlurOnly as src\hlsl\NewVegas\Compute\DepthOfField.frag (EffectRecord::ExtRender)
	// UNOFFICIAL 2026-10-25 (NVR DXVK): technique AutofocusBokeh (0) as four pipelines and six passes through the frame chain (DepthOfFieldFocus,
	// Mosaic, Bokeh, Combine .frag): see ExtRender
	bool	ExtRender(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) override;
	ExtPass	extPass;
	ExtPass	extFocus, extMosaic, extBokeh, extCombine;

	// UNOFFICIAL 2026-10-26 (NVR DXVK, fork-only): [Shaders.DepthOfField.Bokeh].
	struct BokehStruct {
		bool	Bokeh;
		int		BokehShape;			// 0 disc, 5..8 sides
		float	BokehThreshold;		// luma of the displayed colour above which a highlight scatters
		float	BokehIntensity;
		float	BokehSize;			// sprite radius at full blur, pixels at 1080p (scaled with the screen height)
		float	BokehRotation;		// polygon rotation, degrees
		int		BokehMaxSprites;
	};
	BokehStruct	Bokeh = {};
	void	Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface, UINT techniqueIndex, bool ClearRenderTarget, IDirect3DSurface9* SourceBuffer) override;
private:
	bool	ModernWanted() const;
	bool	ModernReady();
	bool	RenderModernPbr(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget, IDirect3DSurface9* RenderedSurface);
	void	ModernRelease();

	ID3D9NvrExtPipeline*	pbrFocusPipe = nullptr;
	ID3D9NvrExtPipeline*	pbrPrefilterPipe = nullptr;
	ID3D9NvrExtPipeline*	pbrTilePipe = nullptr;
	ID3D9NvrExtPipeline*	pbrGatherPipe = nullptr;
	ID3D9NvrExtPipeline*	pbrFillPipe = nullptr;
	ID3D9NvrExtPipeline*	pbrCombinePipe = nullptr;
	IDirect3DTexture9*		pbrFocusTex[2] = {};
	IDirect3DSurface9*		pbrFocusSurf[2] = {};
	IDirect3DTexture9*		pbrPrefilterTex = nullptr;
	IDirect3DSurface9*		pbrPrefilterSurf = nullptr;
	IDirect3DTexture9*		pbrCoCTex = nullptr;
	IDirect3DSurface9*		pbrCoCSurf = nullptr;
	IDirect3DTexture9*		pbrTileTex[2] = {};
	IDirect3DSurface9*		pbrTileSurf[2] = {};
	IDirect3DTexture9*		pbrFarTex[2] = {};
	IDirect3DSurface9*		pbrFarSurf[2] = {};
	IDirect3DTexture9*		pbrNearTex[2] = {};
	IDirect3DSurface9*		pbrNearSurf[2] = {};
	UINT					pbrHalfW = 0, pbrHalfH = 0, pbrTileW = 0, pbrTileH = 0;
	int						pbrFocusIdx = 0;
	bool					pbrTried = false;
	bool					pbrFailed = false;
	bool					pbrLogged = false;
	UINT					pbrLastFrame = 0;
	double					pbrLastTime = -1.0;
	double					pbrAimHoldUntil = 0.0;
	float					pbrAdsBlend = 0.0f;
	float					pbrPipBoyBlend = 0.0f;

	bool	BokehWanted() const { return Bokeh.Bokeh && !bokehFailed; }
	bool	BokehReady();
	bool	BokehScatter(IDirect3DDevice9* Device, IDirect3DBaseTexture9* depth);	// detect + splat into bokehAccum; false: not done
	void	BokehRelease();
	ID3D9NvrExtPipeline*	bokehScatter = nullptr;
	ID3D9NvrExtPipeline*	bokehCombine = nullptr;
	ID3D9NvrExtPipeline*	bokehResolve = nullptr;	// the sprite buffer into bokehTexture (half resolution, RGBA16F)
	IDirect3DTexture9*		bokehTexture = nullptr;
	IDirect3DSurface9*		bokehSurface = nullptr;
	ID3D9NvrExtBuffer*		bokehSprites = nullptr;
	ID3D9NvrExtBuffer*		bokehAccum = nullptr;
	UINT					bokehW = 0, bokehH = 0, bokehMax = 0;
	bool					bokehTried = false;
	bool					bokehFailed = false;
	UINT					bokehFrames = 0;
};
