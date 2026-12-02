#pragma once
// UNOFFICIAL 2026-12-02 PBR v2 port: shared IBL cubemap dummy fallback and constant-buffer packing
// for DeferredSun and DeferredLamps compute passes.
#include "DxvkCompute.h"
#include "ShaderManager.h"

namespace PbrV2Helper {
	inline IDirect3DCubeTexture9* DummyEnvCube = nullptr;
	inline bool DummyEnvTried = false;

	inline IDirect3DBaseTexture9* EnsureDummyCube(IDirect3DDevice9* d) {
		if (DummyEnvCube) return static_cast<IDirect3DBaseTexture9*>(DummyEnvCube);
		if (DummyEnvTried || !d) return nullptr;
		DummyEnvTried = true;
		IDirect3DCubeTexture9* cube = nullptr;
		if (FAILED(d->CreateCubeTexture(1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &cube, nullptr)) || !cube)
			return nullptr;
		for (int f = 0; f < 6; f++) {
			IDirect3DSurface9* face = nullptr;
			if (SUCCEEDED(cube->GetCubeMapSurface((D3DCUBEMAP_FACES)f, 0, &face)) && face) {
				d->ColorFill(face, nullptr, D3DCOLOR_ARGB(0, 0, 0, 0));
				face->Release();
			}
		}
		DummyEnvCube = cube;
		return static_cast<IDirect3DBaseTexture9*>(DummyEnvCube);
	}

	inline IDirect3DBaseTexture9* FillIblConstants(IDirect3DDevice9* d, bool isViewModel,
		float pbrIbl[4], float pbrAmb[4], float pbrReflHandoff[4])
	{
		const PBRShaders* pbr = TheShaderManager ? TheShaderManager->Shaders.PBR : nullptr;
		const ReflectionsEffect* refl = TheShaderManager ? TheShaderManager->Effects.Reflections : nullptr;
		const bool cubeReady = refl && refl->CubeReady() && refl->Cubes.EnvSlot != nullptr;

		pbrIbl[0] = (cubeReady && pbr) ? std::clamp(pbr->Constants.EnvCube.x, 0.0f, 1.0f) : 0.0f;
		pbrIbl[1] = cubeReady ? (std::max)(refl->Constants.Cube2.z, 1.0f) : 5.0f;
		const float reflectivity = pbr ? (TheShaderManager->GameState.isExterior ? pbr->ReflectivitySettings.Exterior : pbr->ReflectivitySettings.Interior) : 1.0f;
		float metalRefl = pbr ? pbr->MetalSettings.Reflections * reflectivity : 0.75f;
		if (isViewModel && refl && refl->WeaponReflectionsActive()) {
			metalRefl *= (1.0f - std::clamp(refl->Settings.RtWeapon * 0.7f, 0.0f, 0.85f));
		}
		pbrIbl[2] = metalRefl;
		pbrIbl[3] = (cubeReady && pbr) ? pbr->Constants.EnvCube.w : 1.0f;

		const D3DXVECTOR4& sa = TheShaderManager ? TheShaderManager->ShaderConst.sunAmbient : D3DXVECTOR4(0.0f, 0.0f, 0.0f, 0.0f);
		const float gamma = pbr && pbr->Constants.Linear.x > 1.0f ? pbr->Constants.Linear.x : 1.0f;
		const float linAmb = pbr ? pbr->Constants.LinearScales.y : 1.0f;
		pbrAmb[0] = powf((std::max)(sa.x, 0.0f), gamma) * linAmb;
		pbrAmb[1] = powf((std::max)(sa.y, 0.0f), gamma) * linAmb;
		pbrAmb[2] = powf((std::max)(sa.z, 0.0f), gamma) * linAmb;
		pbrAmb[3] = std::clamp(reflectivity, 0.0f, 3.0f);

		const bool reflOn = refl && refl->Enabled;
		if (isViewModel) {
			pbrReflHandoff[0] = (reflOn && refl->WeaponReflectionsActive()) ? std::clamp(refl->Settings.RtWeapon, 0.0f, 1.0f) : 0.0f;
			pbrReflHandoff[1] = 0.65f;
		} else {
			pbrReflHandoff[0] = reflOn ? std::clamp(refl->Settings.MaterialReflect, 0.0f, 1.0f) : 0.0f;
			pbrReflHandoff[1] = reflOn ? (refl->UnifiedIblReach() > 0.0f ? 1.0f : std::clamp(refl->Settings.MaterialMaxRoughness, 0.05f, 1.0f)) : 0.45f;
		}
		pbrReflHandoff[2] = 0.0f;
		pbrReflHandoff[3] = 0.0f;

		return cubeReady ? static_cast<IDirect3DBaseTexture9*>(refl->Cubes.EnvSlot) : EnsureDummyCube(d);
	}
}
