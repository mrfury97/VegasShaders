#pragma once

// UNOFFICIAL 2026-11-29 Occlusion ([Main.Main.Performance] Occlusion; docs/DESIGN.md "Occlusion culling"). The game culls only by the
// view cone, fade distance and LOD: everything inside the view is drawn, even behind a wall. This hides, from the main view only, what
// the world's own depth proves covered. Deferred renderer only (it needs the deferred depth and the G-buffer).
//   1. The grid (GPU, once a frame, AtDepth): at the main opaque list's end (Render.cpp DeferredSpan, right after DeferredDepth::AtSpanEnd)
//      a small D3D9 pass (Shaders/OcclusionGrid.hlsl) turns the world's linear view z and the G-buffer's COLOR3 into one cell per ~8 x 8
//      pixels: the farthest view z that may hide things (actors and sky count as "nothing in front") and the nearest view z. It is copied
//      into a ring of 4 system-memory surfaces (GetRenderTargetData) and locked a few frames later without waiting (the Diagnostics.cpp
//      pattern), on native D3D9 and under DXVK alike.
//   2. Now's view (CPU, BeginMain, at the start of the main view's gathering): the newest grid that has arrived (2-4 frames old) is moved
//      to where the current camera sees it (each cell's point is reprojected; where several land in one cell the farthest wins; holes stay
//      "nothing in front"), then reduced to a few coarser levels (max of 2 x 2).
//   3. The test (CPU, in the engine's own OnVisible calls of the main view): the node's box (8 corners: oriented from its meshes' vertices,
//      or its bound) is projected with the current camera; it is covered when its nearest point lies beyond the farthest occluder of every
//      cell it touches. A node covered in 2 frames running is skipped (the engine then skips its walk, its draws and their lamp passes);
//      it is drawn again the first frame it is not covered.
// Object handling (which nodes, their boxes, land quadrants / grass groups / terrain LOD chunks under BSMultiBoundNode, trees) comes from
// the owner's FNV-Occlusion-Culling 1.2.3 (GPL-3, github.com/mrfury97/FNV-Occlusion-Culling), without its occlusion queries, scheduler,
// camera guard and two-answer rule. Never hidden: the player, anything within NearDistance, water, projectiles, a fade node that has not
// faded in yet (VS's RT scene walk skips fade alpha 0: the old plugin's objects hidden from load never faded in and left RT).
// Hooks (checked by fnvlookup / the .rdata; chained to whatever is there): the main gathering call 0x87415B (TESMain::DrawScene ->
// BSShaderUtil::AccumulateScene 0xB6BEE0; CpuSplit wraps it too), and the OnVisible vtable slots of BSFadeNode (0x10A9064 -> 0xB4E490),
// BSTreeNode (0x10669B8 -> 0x66BF50) and BSMultiBoundNode (0x10C1DE8 -> 0xC46F60, often lStewieAl's Tweaks first).
// [Main.Main.Performance] Occlusion: 0 off (nothing drawn, nothing hidden), 1 on, 2 measure only (everything as 1, nothing hidden: the
// log's counts and costs for an A/B). Live. Log: an OCCLUSION block every 300 world frames while F10 profiling is on, with a false-cull
// check: when a frame's own grid arrives, every box that frame hid is tested again against it, in that frame's own view (a box not
// covered there was hidden wrongly).

#include <vector>
#include <unordered_map>
#include <cmath>
#include <cstring>
#include "GpuProfiler.h"
#include "DeferredDepth.h"
#include "CapturedNormals.h"
#include "ShaderRecord.h"
#include "RenderRect.h"

namespace Occlusion {

	inline const char* kSection = "Main.Main.Performance";
	constexpr float kNothing = 1.0e30f;			// a cell with nothing in front (sky, actors, a hole)
	constexpr float kNearDistance = 300.0f;		// boxes closer than this are never hidden
	constexpr float kMinRadius = 40.0f;			// smaller objects are never tested (the old plugin's release INI)
	constexpr float kTightBoxMargin = 4.0f;		// a box measured from the vertices is padded off its own surfaces
	constexpr UInt32 kMaxAge = 6;				// a grid older than this (frames) is not used
	constexpr float kMaxMove = 400.0f;			// nor one made more than this far from the camera's place now
	constexpr int kLevels = 6;

	inline int Mode = 0;						// this frame: 0 off, 1 hide, 2 measure only
	inline bool Faulted = false, Installed = false;
	inline DWORD MainThread = 0;

	template <typename T> inline T& At(void* base, UInt32 offset) { return *(T*)((char*)base + offset); }

	// ---- engine facts (the old plugin's, checked there against fnvlookup and the .rdata) ----
	namespace Game {
		constexpr UInt32 PlayerPtr = 0x011DEA3C;
		constexpr UInt32 Form_Type = 0x04, Form_ID = 0x0C, Ref_Base = 0x20;
		constexpr UInt32 Ni_Name = 0x08, Obj_Controllers = 0x0C, Ni_Parent = 0x18, Ni_WorldBound = 0x20, Ni_Flags = 0x30;
		constexpr UInt32 Ni_WorldRotate = 0x68, Ni_WorldTranslate = 0x8C, Ni_WorldScale = 0x98;
		constexpr UInt32 Node_ChildBase = 0xA0, Node_ChildSize = 0xA6;
		constexpr UInt32 Fade_Alpha = 0xB8, Fade_MultType = 0xC4, Fade_LinkedRef = 0xCC;
		constexpr UInt32 RTTI_NiNode = 0x011F4428, RTTI_NiGeometry = 0x011F4ACC, RTTI_NiTriBasedGeom = 0x011F5B70;
		constexpr UInt32 Geo_ModelData = 0xB8, Geo_SkinInstance = 0xBC;
		constexpr UInt32 Data_Vertices = 0x08, Data_Bound = 0x10, Data_Vertex = 0x20;
		constexpr UInt32 MBNode_MultiBound = 0xAC, MB_Shape = 0x0C, MBAABB_Center = 0x0C, MBAABB_HalfExtents = 0x18, Vtbl_MBAABB = 0x0101E8E4;
		constexpr UInt32 Culler_Planes = 0x2C;
		constexpr int VSlot_GetRTTI = 2, VSlot_MBShapeWithinFrustum = 0x9C / 4;
		enum : UInt8 { kACTI = 21, kTACT = 22, kTERM = 23, kDOOR = 28, kLIGH = 30, kPWAT = 35, kCharacter = 59, kCreature = 60,
			kMissile = 61, kFlame = 64, kContBeam = 105 };
		enum : UInt32 { kLodActors = 3, kLodBodyPart = 7, kLodMenu = 8, kLodInvisible = 9 };
		constexpr UInt32 Call_MainAccumulate = 0x0087415B, Fn_AccumulateScene = 0x00B6BEE0;
		constexpr UInt32 Vtbl_FadeOnVisible = 0x010A9064, Fn_FadeOnVisible = 0x00B4E490;
		constexpr UInt32 Vtbl_TreeOnVisible = 0x010669B8, Fn_TreeOnVisible = 0x0066BF50;
		constexpr UInt32 Vtbl_MultiBoundOnVisible = 0x010C1DE8, Fn_MultiBoundOnVisible = 0x00C46F60;
	}

	typedef const void* (__thiscall* GetRTTI_t)(const void*);
	inline bool IsKindOf(void* object, UInt32 rtti) {
		const void* r = (*(GetRTTI_t**)object)[Game::VSlot_GetRTTI](object);
		for (int i = 0; r && i < 16; ++i) {
			if ((UInt32)r == rtti) return true;
			r = *(const void* const*)((const char*)r + 4);
		}
		return false;
	}
	inline const char* RttiName(void* object) {
		const void* r = (*(GetRTTI_t**)object)[Game::VSlot_GetRTTI](object);
		return r ? *(const char* const*)r : "?";
	}
	inline bool NameIs(void* node, const char* name) { const char* n = node ? At<const char*>(node, Game::Ni_Name) : nullptr; return n && strcmp(n, name) == 0; }

	// ---- a camera (the main view's NiCamera: rotation columns forward, up, right; frustum at distance 1) ----
	struct View {
		float pos[3], fwd[3], up[3], side[3];
		float l, r, t, b, n;
		bool valid;
	};
	inline View Now = {};
	inline UInt32 NowFrame = 0;

	inline void ReadCamera(NiCamera* cam, View& v) {
		const NiMatrix33& a = cam->m_worldTransform.rot;
		const NiPoint3& p = cam->m_worldTransform.pos;
		v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = p.z;
		for (int i = 0; i < 3; i++) { v.fwd[i] = a.data[i][0]; v.up[i] = a.data[i][1]; v.side[i] = a.data[i][2]; }
		// without TAA / DLSS jitter (it shifts the frustum's edges by a fraction of a pixel each frame, after the shadow maps): centred, same size
		const float hw = (cam->Frustum.Right - cam->Frustum.Left) * 0.5f, hh = (cam->Frustum.Top - cam->Frustum.Bottom) * 0.5f;
		v.l = -hw; v.r = hw; v.t = hh; v.b = -hh; v.n = cam->Frustum.Near;
		v.valid = v.r > v.l && v.t > v.b && v.n > 0.0f && !cam->Frustum.Ortho;
	}

	// ---- the grid (GPU) and its copies ----
	inline ShaderRecordPixel* GridPass = nullptr;
	inline bool GridFailed = false;
	inline IDirect3DTexture9* GridTexture[4] = {};
	inline IDirect3DSurface9* GridSurface[4] = {};		// one target per frame of the ring
	inline IDirect3DSurface9* GridSys[4] = {};
	// Native D3D9: GetRenderTargetData mostly blocks until the GPU has finished what it copies, so the copy is of the target drawn 2 frames
	// before (finished by then). Under DXVK it is recorded in order and never blocks: copied the frame it is drawn.
	inline bool DelayedCopy = true;
	inline UInt32 GridFrame = 0;							// the frame the last grid was drawn in (once a frame, even with 2 world lists)
	inline UINT GridW = 0, GridH = 0;				// the target: one cell per 8 x 8 screen pixels
	constexpr UINT kMaxCpuW = 320;					// wider grids are halved (max / min of 2 x 2) as they are read back
	struct Copy { bool drawn, waiting; UInt32 frame, copyFrame; UINT w, h; View view; void* place; IDirect3DQuery9* done; };
	inline Copy Ring[4] = {};
	inline std::vector<float> Src;					// the newest grid read back: (farthest, nearest) per cell, SrcW x SrcH
	inline UINT SrcW = 0, SrcH = 0;
	inline View SrcView = {};
	inline UInt32 SrcFrame = 0;
	inline bool SrcValid = false;
	inline void* SrcPlace = nullptr;
	// The grid read back before the newest one: while the camera stands still, a cell hides things only if it did in both (the farther
	// of the two), so what moves between frames (swaying grass and leaves, animated signs, a door opening) never hides anything.
	inline std::vector<float> Prev;
	inline std::vector<float> SrcAll;				// the newest grid's farthest view z with actors counted (the false-cull check only)
	inline UINT PrevW = 0, PrevH = 0;
	inline View PrevView = {};
	inline UInt32 PrevFrame = 0;
	inline bool PrevValid = false;
	inline int CamLogs = 0, FalseLogs = 0;
	inline float SrcMinNear = 1.0f;					// the nearest view z in the grid (the still-camera rule's parallax)
	inline std::vector<float> Level[kLevels];		// now's view: level 0 (SrcW x SrcH), then max of 2 x 2
	inline UINT LevelW[kLevels] = {}, LevelH[kLevels] = {};
	inline std::vector<UInt8> LevelSet;
	inline std::vector<float> Half;				// the grid read back halved, while the camera moves
	inline bool Valid = false;						// this frame's tests can hide
	inline bool Checking = false;					// the false-cull check is testing (its looser, exact rule)
	inline int SlowLockLogs = 0;
	// The view the tests project with: now's (the grid moved to it), or the grid's own when the camera has not moved (only turned: what
	// can be seen from a point does not depend on where one looks, so no move is needed; a box reaching past that view's edge is drawn).
	inline View TestView = {};
	inline bool InGridView = false;
	inline bool SameAim = false;	// in the grid's view, and the camera has not turned either: parts off its edges are off screen now too
	// its projection, ready for the tests: u = x / z * Su + Ou, w = y / z * Sw + Ow (cells of level 0)
	inline float Su = 0, Ou = 0, Sw = 0, Ow = 0;

	// ---- statistics (logged every 300 world frames while F10 profiling is on) ----
	struct Stats {
		double frames = 0, validFrames = 0, stillFrames = 0, lockMax = 0, lockSlow = 0, age = 0, lockMs = 0, reprojectMs = 0, testMs = 0, copyMs = 0, gridFrames = 0, late = 0, tests = 0;
		double objects = 0, objTested = 0, objHidden = 0, objGeoms = 0, objHiddenGeoms = 0;
		double moving = 0, movingHidden = 0, trees = 0, treesHidden = 0;
		double land = 0, landHidden = 0, grass = 0, grassHidden = 0, lod = 0, lodHidden = 0;
		double nearCam = 0, smallObj = 0, fading = 0, offView = 0, boxesBuilt = 0;
		double sunCasters = 0, sunHidden = 0, sunTight = 0, sunMs = 0, sunSelfSeen = 0, sunNear = 0;
		double stableFrames = 0, skippedTests = 0, camMismatch = 0, placeChanged = 0, checked = 0, falseCulls = 0, checkFrames = 0, rebuiltBound = 0, animated = 0;
	};
	inline Stats S = {};
	inline LARGE_INTEGER QpcFreq = {};
	inline double MsSince(const LARGE_INTEGER& t0) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)QpcFreq.QuadPart; }

	inline void OnFault(const char* where) {
		Faulted = true;
		Logger::Log("[ERROR] UNOFFICIAL Occlusion: an exception in %s; occlusion culling is off for this session", where);
	}

	// TextureManager::Initialize: the grid target and its copies.
	inline void MakeTextures(IDirect3DDevice9* d, UINT screenW, UINT screenH) {
		QueryPerformanceFrequency(&QpcFreq);
		GridW = (screenW + 7) / 8; GridH = (screenH + 7) / 8;
		bool ok = true;
		for (int i = 0; ok && i < 4; i++)
			ok = SUCCEEDED(d->CreateTexture(GridW, GridH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A32B32G32R32F, D3DPOOL_DEFAULT, &GridTexture[i], NULL)) &&
				SUCCEEDED(GridTexture[i]->GetSurfaceLevel(0, &GridSurface[i])) &&
				SUCCEEDED(d->CreateOffscreenPlainSurface(GridW, GridH, D3DFMT_A32B32G32R32F, D3DPOOL_SYSTEMMEM, &GridSys[i], NULL));
		// an event after each copy: the copy is locked only once the GPU has passed it (a lock DXVK would otherwise wait on, up to 27 ms
		// right after a load on the bench, 2026-11-30)
		for (int i = 0; ok && i < 4; i++) if (FAILED(d->CreateQuery(D3DQUERYTYPE_EVENT, &Ring[i].done))) Ring[i].done = nullptr;
		{
			HMODULE m = GetModuleHandleA("d3d9.dll");
			char path[MAX_PATH] = {};
			DelayedCopy = !(m && GetModuleFileNameA(m, path, MAX_PATH) && DxvkLoader::IsDxvk(path, m));
		}
		if (!ok) {
			GridFailed = true;
			Logger::Log("[ERROR] UNOFFICIAL Occlusion: could not make its %ux%u G32R32F grid and copies: occlusion culling off", GridW, GridH);
			return;
		}
		Src.assign(GridW * GridH * 2, kNothing);
		Prev.assign(GridW * GridH * 2, kNothing);
		SrcAll.assign(GridW * GridH, kNothing);
		Half.assign(GridW * GridH * 2, kNothing);
		UINT w = GridW, h = GridH;
		for (int k = 0; k < kLevels; k++) { Level[k].assign(w * h, kNothing); w = (w + 1) / 2; h = (h + 1) / 2; }
		LevelSet.assign(GridW * GridH, 0);
		Logger::Log("UNOFFICIAL Occlusion: grid %ux%u (8 x 8 pixel cells at %ux%u; read back at most %u wide), a ring of 4; %s", GridW, GridH, screenW, screenH, kMaxCpuW,
			DelayedCopy ? "native D3D9: each grid is copied 2 frames after it is drawn" : "DXVK: each grid is copied the frame it is drawn");
	}

	// ShaderManager::Initialize: the grid pass.
	inline void LoadShaders() {
		if (GridFailed || GridPass) return;
		static D3DXMACRO none[1] = { { NULL, NULL } };
		ShaderTemplate tmpl = {};
		tmpl.Name = "OcclusionGrid";
		GridPass = (ShaderRecordPixel*)ShaderRecord::LoadShader("OcclusionGrid.pso", NULL, tmpl, "Occlusion\\", none);
		if (!GridPass) { GridFailed = true; Logger::Log("[ERROR] UNOFFICIAL Occlusion: the grid pass (Shaders\\OcclusionGrid.hlsl) did not load: occlusion culling off"); }
	}

	// Where the player is: the interior cell, or the worldspace outdoors. A grid made elsewhere is never used (a door between rooms that
	// sit at the same coordinates, a short load screen).
	inline void* CurrentPlace() {
		if (!Player || !Player->parentCell) return nullptr;
		return Player->parentCell->IsInterior() ? (void*)Player->parentCell : (void*)Player->GetWorldSpace();
	}

	inline int ReadMode() {
		if (Faulted || GridFailed || !GridPass) return 0;
		const int m = TheSettingManager->GetSettingI(kSection, "Occlusion");
		return m >= 0 && m <= 2 ? m : 0;
	}

	// Render.cpp DeferredSpan, right after DeferredDepth::AtSpanEnd: this frame's grid, then its copy into the ring.
	inline void AtDepth(IDirect3DDevice9* d) {
		const UInt32 f = DeferredDepth::FrameNumber();
		if (Mode == 0 || !Now.valid || NowFrame != f || !GridSurface[0] || GridFrame == f) return;
		if (!DeferredDepth::EnsureLinear(d)) return;
		GridFrame = f;
		Copy& slot = Ring[f & 3];
		const UINT rectW = RenderRect::Active() ? (UINT)RenderRect::Width(DeferredDepth::Width) : DeferredDepth::Width;
		const UINT rectH = RenderRect::Active() ? (UINT)RenderRect::Height(DeferredDepth::Height) : DeferredDepth::Height;
		const UINT w = (std::min)((rectW + 7) / 8, GridW), h = (std::min)((rectH + 7) / 8, GridH);
		{
			static GpuTimer timer("Occlusion grid");
			GpuProfileScope gpu(timer, d);
			DeferredDepth::SavedState saved(d);
			d->SetDepthStencilSurface(nullptr);
			d->SetRenderTarget(0, GridSurface[f & 3]);
			const D3DVIEWPORT9 vp = { 0, 0, w, h, 0.0f, 1.0f };
			d->SetViewport(&vp);
			d->SetPixelShader(GridPass->ShaderHandle);
			d->SetTexture(0, DeferredDepth::LinearTexture);
			DeferredDepth::PointStates(d, 0);
			IDirect3DTexture9* normals = CapturedNormals::Texture;
			d->SetTexture(1, normals);
			DeferredDepth::PointStates(d, 1);
			const float c0[4] = { (float)rectW, (float)rectH, 1.0f / (float)DeferredDepth::Width, 1.0f / (float)DeferredDepth::Height };
			const float c1[4] = { 8.0f, 8.0f, normals ? 1.0f : 0.0f, 0.0f };
			d->SetPixelShaderConstantF(0, c0, 1);
			d->SetPixelShaderConstantF(1, c1, 1);
			DeferredDepth::Quad(d, (float)w, (float)h);
		}
		slot.drawn = true; slot.waiting = false; slot.frame = f; slot.w = w; slot.h = h; slot.view = Now; slot.place = CurrentPlace();
		S.gridFrames += 1;
		// the copy into system memory: this grid (DXVK), or the one drawn 2 frames ago (native D3D9)
		Copy& c = DelayedCopy ? Ring[(f - 2) & 3] : slot;
		if (!c.drawn || (DelayedCopy && c.frame != f - 2)) return;
		LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
		const HRESULT hr = d->GetRenderTargetData(GridSurface[c.frame & 3], GridSys[c.frame & 3]);
		S.copyMs += MsSince(t0);
		c.drawn = false;
		c.waiting = SUCCEEDED(hr);
		c.copyFrame = f;
		if (c.waiting && c.done) c.done->Issue(D3DISSUE_END);
	}

	// The newest finished copy into Src (never waits). Wider than kMaxCpuW: halved on the way (farthest of 2 x 2, nearest of 2 x 2).
	inline void ReadBack(UInt32 f) {
		int order[4] = { -1, -1, -1, -1 }, n = 0;
		for (int i = 0; i < 4; i++) if (Ring[i].waiting && Ring[i].frame < f) order[n++] = i;
		for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (Ring[order[b]].frame > Ring[order[a]].frame) { const int t = order[a]; order[a] = order[b]; order[b] = t; }
		for (int k = 0; k < n; k++) {
			Copy& c = Ring[order[k]];
			if (f - c.copyFrame < (DelayedCopy ? 1u : 2u)) continue;	// the GPU is most likely still on it
			if (c.done && c.done->GetData(NULL, 0, 0) != S_OK) { S.late += 1; continue; }	// it is: never wait (no flush asked)
			D3DLOCKED_RECT lock = {};
			LARGE_INTEGER tl; QueryPerformanceCounter(&tl);
			const HRESULT hr = GridSys[order[k]]->LockRect(&lock, NULL, D3DLOCK_READONLY | D3DLOCK_DONOTWAIT);
			const double lockMs = MsSince(tl);
			if (lockMs > 2.0 && SlowLockLogs < 20) {
				SlowLockLogs++;
				Logger::Log("[WARNING] UNOFFICIAL Occlusion: the grid copy's lock took %.2f ms (frame %u, the copy %u frames old, result %08lX)", lockMs, f, f - c.frame, hr);
			}
			if (hr == D3DERR_WASSTILLDRAWING) { S.late += 1; continue; }
			if (FAILED(hr)) { c.waiting = false; continue; }
			if (SrcValid) { Prev.swap(Src); PrevW = SrcW; PrevH = SrcH; PrevView = SrcView; PrevFrame = SrcFrame; PrevValid = true; }
			if (c.w <= kMaxCpuW) {
				SrcW = c.w; SrcH = c.h;
				for (UINT y = 0; y < SrcH; y++) {
					const float* r = (const float*)((const char*)lock.pBits + y * lock.Pitch);
					float* out = &Src[y * SrcW * 2];
					float* all = &SrcAll[y * SrcW];
					for (UINT x = 0; x < SrcW; x++) { out[x * 2] = r[x * 4]; out[x * 2 + 1] = r[x * 4 + 1]; all[x] = r[x * 4 + 2]; }
				}
			}
			else {
				SrcW = (c.w + 1) / 2; SrcH = (c.h + 1) / 2;
				for (UINT y = 0; y < SrcH; y++) {
					const float* r0 = (const float*)((const char*)lock.pBits + (y * 2) * lock.Pitch);
					const float* r1 = (const float*)((const char*)lock.pBits + (std::min)(y * 2 + 1, c.h - 1) * lock.Pitch);
					float* out = &Src[y * SrcW * 2];
					float* all = &SrcAll[y * SrcW];
					for (UINT x = 0; x < SrcW; x++) {
						const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, c.w - 1);
						out[x * 2] = (std::max)((std::max)(r0[x0 * 4], r0[x1 * 4]), (std::max)(r1[x0 * 4], r1[x1 * 4]));
						out[x * 2 + 1] = (std::min)((std::min)(r0[x0 * 4 + 1], r0[x1 * 4 + 1]), (std::min)(r1[x0 * 4 + 1], r1[x1 * 4 + 1]));
						all[x] = (std::max)((std::max)(r0[x0 * 4 + 2], r0[x1 * 4 + 2]), (std::max)(r1[x0 * 4 + 2], r1[x1 * 4 + 2]));
					}
				}
			}
			GridSys[order[k]]->UnlockRect();
			SrcView = c.view; SrcFrame = c.frame; SrcValid = true; SrcPlace = c.place;
			SrcMinNear = 1.0e30f;
			for (UINT q = 0; q < SrcW * SrcH; q++) SrcMinNear = (std::min)(SrcMinNear, Src[q * 2 + 1]);
			for (int i = 0; i < 4; i++) if (Ring[i].waiting && Ring[i].frame <= c.frame) Ring[i].waiting = false;	// older ones are not needed
			return;
		}
	}

	inline void LevelSizes(UINT W, UINT H) {
		UINT w = W, h = H;
		for (int k = 0; k < kLevels; k++) { LevelW[k] = w; LevelH[k] = h; w = (w + 1) / 2; h = (h + 1) / 2; }
	}
	inline void BuildMips() {
		for (int L = 1; L < kLevels; L++) {
			const float* a = Level[L - 1].data();
			float* b = Level[L].data();
			const UINT aw = LevelW[L - 1], ah = LevelH[L - 1], bw = LevelW[L], bh = LevelH[L];
			for (UINT y = 0; y < bh; y++) {
				const float* r0 = a + (y * 2) * aw;
				const float* r1 = a + (std::min)(y * 2 + 1, ah - 1) * aw;
				for (UINT x = 0; x < bw; x++) {
					const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, aw - 1);
					b[y * bw + x] = (std::max)((std::max)(r0[x0], r0[x1]), (std::max)(r1[x0], r1[x1]));
				}
			}
		}
	}
	inline void SetProjection(const View& v) {
		TestView = v;
		const float fu = (float)LevelW[0] / (v.r - v.l), fv = (float)LevelH[0] / (v.t - v.b);
		Su = fu; Ou = -v.l * fu; Sw = -fv; Ow = v.t * fv;
	}

	// The camera has not moved: the grid as it is, in its own view.
	inline bool SameView(const View& a, const View& b) {	// (a standing camera still wobbles by float noise)
		const float dx = a.pos[0] - b.pos[0], dy = a.pos[1] - b.pos[1], dz = a.pos[2] - b.pos[2];
		const float f = a.fwd[0] * b.fwd[0] + a.fwd[1] * b.fwd[1] + a.fwd[2] * b.fwd[2];
		const float u = a.up[0] * b.up[0] + a.up[1] * b.up[1] + a.up[2] * b.up[2];
		return dx * dx + dy * dy + dz * dz < 1.0e-4f && f > 0.9999995f && u > 0.9999995f && std::fabs(a.l - b.l) < 1.0e-5f && std::fabs(a.t - b.t) < 1.0e-5f;
	}
	inline void InPlace() {
		LevelSizes(SrcW, SrcH);
		float* dst = Level[0].data();
		if (PrevValid && SrcFrame - PrevFrame <= 2 && PrevW == SrcW && PrevH == SrcH && SameView(PrevView, SrcView)) {
			for (UINT k = 0; k < SrcW * SrcH; k++) dst[k] = (std::max)(Src[k * 2], Prev[k * 2]);
			S.stableFrames += 1;
		}
		else for (UINT k = 0; k < SrcW * SrcH; k++) dst[k] = Src[k * 2];
		BuildMips();
		SetProjection(SrcView);
		InGridView = true;
		{
			const float f = Now.fwd[0] * SrcView.fwd[0] + Now.fwd[1] * SrcView.fwd[1] + Now.fwd[2] * SrcView.fwd[2];
			const float u = Now.up[0] * SrcView.up[0] + Now.up[1] * SrcView.up[1] + Now.up[2] * SrcView.up[2];
			SameAim = f > 0.9999995f && u > 0.9999995f && std::fabs(Now.l - SrcView.l) < 1.0e-5f && std::fabs(Now.t - SrcView.t) < 1.0e-5f;
		}
	}

	// (farthest, nearest) pairs halved: the farthest of 2 x 2, the nearest of 2 x 2.
	inline void Halve(const float* in, UINT W, UINT H, float* out, UINT& w, UINT& h) {
		w = (W + 1) / 2; h = (H + 1) / 2;
		for (UINT y = 0; y < h; y++) {
			const float* r0 = in + (y * 2) * W * 2;
			const float* r1 = in + (std::min)(y * 2 + 1, H - 1) * W * 2;
			for (UINT x = 0; x < w; x++) {
				const UINT x0 = x * 2, x1 = (std::min)(x0 + 1, W - 1);
				out[(y * w + x) * 2] = (std::max)((std::max)(r0[x0 * 2], r0[x1 * 2]), (std::max)(r1[x0 * 2], r1[x1 * 2]));
				out[(y * w + x) * 2 + 1] = (std::min)((std::min)(r0[x0 * 2 + 1], r0[x1 * 2 + 1]), (std::min)(r1[x0 * 2 + 1], r1[x1 * 2 + 1]));
			}
		}
	}

	// The camera moved: the grid (src, W x H pairs) moved to now's view, then the coarser levels.
	inline void Reproject(const float* srcGrid, UINT W, UINT H) {
		LevelSizes(W, H);
		float* dst = Level[0].data();
		UInt8* set = LevelSet.data();
		memset(set, 0, W * H);
		const View& s = SrcView; const View& v = Now;
		// the source's axes and place in now's view (x right, y up, z forward)
		float ax[3][3], o[3];
		const float* src[3] = { s.side, s.up, s.fwd };
		for (int k = 0; k < 3; k++) {
			ax[k][0] = src[k][0] * v.side[0] + src[k][1] * v.side[1] + src[k][2] * v.side[2];
			ax[k][1] = src[k][0] * v.up[0] + src[k][1] * v.up[1] + src[k][2] * v.up[2];
			ax[k][2] = src[k][0] * v.fwd[0] + src[k][1] * v.fwd[1] + src[k][2] * v.fwd[2];
		}
		const float dp[3] = { s.pos[0] - v.pos[0], s.pos[1] - v.pos[1], s.pos[2] - v.pos[2] };
		for (int k = 0; k < 3; k++) {
			const float* a = k == 0 ? v.side : k == 1 ? v.up : v.fwd;
			o[k] = dp[0] * a[0] + dp[1] * a[1] + dp[2] * a[2];
		}
		const float zMin = v.n + 1.0f;
		const float su = (s.r - s.l) / (float)W, sv = (s.t - s.b) / (float)H;
		const float fu = (float)W / (v.r - v.l), fv = (float)H / (v.t - v.b);
		for (UINT j = 0; j < H; j++) {
			const float yr = s.t - ((float)j + 0.5f) * sv;
			// the ray's direction in now's view, for x = 0, and its step per cell
			const float rx0 = ax[0][0] * s.l + ax[1][0] * yr + ax[2][0], ry0 = ax[0][1] * s.l + ax[1][1] * yr + ax[2][1], rz0 = ax[0][2] * s.l + ax[1][2] * yr + ax[2][2];
			const float* row = srcGrid + j * W * 2;
			for (UINT i = 0; i < W; i++) {
				const float farZ = row[i * 2];
				const bool nothing = !(farZ < 1.0e29f);
				// sky and actor cells carry "nothing in front" to where they land, so a hole next to them is never filled
				const float zz = nothing ? (std::min)(row[i * 2 + 1], 1.0e6f) : farZ;
				if (!(zz > 0.0f)) continue;
				const float xr = ((float)i + 0.5f) * su;
				const float pz = o[2] + zz * (rz0 + ax[0][2] * xr);
				if (pz < zMin) continue;
				const float px = o[0] + zz * (rx0 + ax[0][0] * xr), py = o[1] + zz * (ry0 + ax[0][1] * xr);
				const float iz = 1.0f / pz;
				const float u = (px * iz - v.l) * fu, w2 = (v.t - py * iz) * fv;
				if (!(u >= 0.0f && u < (float)W && w2 >= 0.0f && w2 < (float)H)) continue;
				const float value = nothing ? kNothing : pz;
				// the cell's footprint now (closer: it covers more cells), never more than it can cover
				const float half = (std::min)(zz * iz, 5.0f) * 0.5f;
				if (half <= 0.5f) {	// no bigger than a cell (the common case): the cell its centre lands in
					const UINT k = (UINT)w2 * W + (UINT)u;
					if (!set[k] || value > dst[k]) dst[k] = value;
					set[k] = 1;
					continue;
				}
				const int x0 = (std::max)((int)std::floor(u - half + 0.001f), 0), x1 = (std::min)((int)std::floor(u + half - 0.001f), (int)W - 1);
				const int y0 = (std::max)((int)std::floor(w2 - half + 0.001f), 0), y1 = (std::min)((int)std::floor(w2 + half - 0.001f), (int)H - 1);
				for (int y = y0; y <= (std::max)(y0, y1); y++)
					for (int x = x0; x <= (std::max)(x0, x1); x++) {
						const UINT k = y * W + x;
						if (!set[k] || value > dst[k]) dst[k] = value;
						set[k] = 1;
					}
			}
		}
		// holes: filled only inside one surface (the 4 neighbours all set and within 2 % of each other: a gap between two surfaces may show
		// what is behind it), else nothing in front
		for (UINT j = 0; j < H; j++)
			for (UINT i = 0; i < W; i++) {
				const UINT k = j * W + i;
				if (set[k]) continue;
				if (i == 0 || j == 0 || i + 1 == W || j + 1 == H || !set[k - 1] || !set[k + 1] || !set[k - W] || !set[k + W]) { dst[k] = kNothing; continue; }
				const float hi = (std::max)((std::max)(dst[k - 1], dst[k + 1]), (std::max)(dst[k - W], dst[k + W]));
				const float lo = (std::min)((std::min)(dst[k - 1], dst[k + 1]), (std::min)(dst[k - W], dst[k + W]));
				dst[k] = (hi < 1.0e29f && hi <= lo * 1.02f) ? -hi : kNothing;	// marked (negative) until all are done
			}
		for (UINT k = 0; k < W * H; k++) if (dst[k] < 0.0f) dst[k] = -dst[k];
		BuildMips();
		SetProjection(Now);
		InGridView = false;
	}

	// Once a frame, for the camera the frame is drawn with: now's camera, the newest grid, now's view of it. Called first by the shadow
	// maps (ShadowManager::RenderShadowMaps, before the main view: their casters are tested too), then by the main view's gathering
	// (the 0x87415B hook), which reuses it when the camera is the same.
	inline void CheckFalseCulls();
	inline void BeginMain(NiCamera* camera, bool again = false) {
		const UInt32 f = DeferredDepth::FrameNumber();
		if (NowFrame == f && Now.valid && !again) return;	// once a frame (the shadow maps' call)
		Mode = ReadMode();
		NowFrame = f;
		Valid = false;
		if (Mode == 0 || !camera) { Now.valid = false; return; }
		ReadCamera(camera, Now);
		if (!again) S.frames += 1;
		LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
		const UInt32 before = SrcFrame;
		ReadBack(f);
		if (SrcValid && SrcFrame != before && GpuTimer::Enabled) CheckFalseCulls();
		{ const double ms = MsSince(t0); S.lockMs += ms; if (ms > S.lockMax) S.lockMax = ms; if (ms > 0.5) S.lockSlow += 1; }
		const bool samePlace = SrcPlace == CurrentPlace();
		if (SrcValid && !samePlace) S.placeChanged += 1;
		if (Now.valid && SrcValid && SrcView.valid && f - SrcFrame <= kMaxAge && samePlace) {
			const float dx = Now.pos[0] - SrcView.pos[0], dy = Now.pos[1] - SrcView.pos[1], dz = Now.pos[2] - SrcView.pos[2];
			const float moved2 = dx * dx + dy * dy + dz * dz;
			if (moved2 <= kMaxMove * kMaxMove) {
				LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
				// still: no move at all, or so little that the nearest thing in the grid shifts by under a quarter cell (parallax)
				const float parallax = std::sqrt(moved2) / (std::max)(SrcMinNear, 1.0f) * ((float)SrcW / (SrcView.r - SrcView.l));
				if (moved2 < 1.0f && parallax < 0.25f) { InPlace(); S.stillFrames += 1; }
				else if (SrcW > 128) {	// moving: a grid of half the cells (4 times less work, a little less culled while moving)
					UINT hw, hh;
					Halve(Src.data(), SrcW, SrcH, Half.data(), hw, hh);
					Reproject(Half.data(), hw, hh);
				}
				else Reproject(Src.data(), SrcW, SrcH);
				S.reprojectMs += MsSince(t1);
				Valid = true;
				S.validFrames += 1;
				S.age += f - SrcFrame;
			}
		}
	}

	// Is the box with these 8 corners (world) covered in now's view?
	inline bool Covered(const float (*c)[3]) {
		if (!Valid) return false;
		S.tests += 1;
		const View& v = TestView;
		const float zNear = v.n + 1.0f;
		float umin = 1e9f, umax = -1e9f, wmin = 1e9f, wmax = -1e9f, zmin = 1e30f;
		for (int k = 0; k < 8; k++) {
			const float d0 = c[k][0] - v.pos[0], d1 = c[k][1] - v.pos[1], d2 = c[k][2] - v.pos[2];
			const float z = d0 * v.fwd[0] + d1 * v.fwd[1] + d2 * v.fwd[2];
			if (z < zNear) return false;	// reaches the camera: drawn
			const float iz = 1.0f / z;
			const float u = (d0 * v.side[0] + d1 * v.side[1] + d2 * v.side[2]) * iz * Su + Ou;
			const float w = (d0 * v.up[0] + d1 * v.up[1] + d2 * v.up[2]) * iz * Sw + Ow;
			umin = (std::min)(umin, u); umax = (std::max)(umax, u); wmin = (std::min)(wmin, w); wmax = (std::max)(wmax, w);
			zmin = (std::min)(zmin, z);
		}
		const int W = (int)LevelW[0], H = (int)LevelH[0];
		if (umax < 0.0f || umin > (float)W || wmax < 0.0f || wmin > (float)H) { S.offView += 1; return false; }
		if (InGridView && !SameAim && (umin < 0.0f || umax > (float)W || wmin < 0.0f || wmax > (float)H)) return false;	// partly outside what the grid saw, maybe in view now
		// a cell more on every side when deciding (the rounding of cells and levels; a box at the very edge of what covers it stays drawn),
		// half a cell for the false-cull check (Checking): the decision is always the stricter of the two
		const float pad = Checking ? 0.5f : 1.0f;
		int i0 = (int)std::floor(umin - pad), i1 = (int)std::floor(umax + pad);
		int j0 = (int)std::floor(wmin - pad), j1 = (int)std::floor(wmax + pad);
		i0 = (std::max)(i0, 0); j0 = (std::max)(j0, 0); i1 = (std::min)(i1, W - 1); j1 = (std::min)(j1, H - 1);
		int L = 0;
		// the finest level where the box spans at most 16 x 16 cells (a coarser cell takes in sky beside the box and keeps it drawn)
		while (L + 1 < kLevels && ((i1 >> L) - (i0 >> L) > 15 || (j1 >> L) - (j0 >> L) > 15)) L++;
		// occluders must lie clearly in front: a little more when the grid was moved to this view (its points are cell centres)
		const float limit = Checking ? zmin - (2.0f + zmin * 0.001f) : InGridView ? zmin - (8.0f + zmin * 0.003f) : zmin - (16.0f + zmin * 0.006f);
		const float* g = Level[L].data();
		const UINT lw = LevelW[L];
		for (int y = j0 >> L; y <= (j1 >> L); y++)
			for (int x = i0 >> L; x <= (i1 >> L); x++)
				if (!(g[y * lw + x] < limit)) return false;
		return true;
	}

	// ---- per node ----
	enum Kind : UInt8 { kNone = 0, kObject, kTree, kMoving, kLand, kGrass, kLod, kSkip };
	struct Record {
		void* ref = nullptr;						// identity, with pos and scale: a freed node's address reused by another object resets the record
		float pos[3] = {}, scale = 0.0f;
		float corner[8][3] = {};
		float mn[3] = {}, mx[3] = {};				// the corners' axis box (the near rule)
		float half[3] = {};						// multibound AABB half extents (land kinds' identity)
		UInt32 lastFrame = 0;
		UInt32 lastTested = 0;						// the frame of its last test (the 2-frame rule counts back-to-back frames only)
		float bound[4] = {};						// the node's world bound when its box was built (rebuilt when it changes)
		UInt16 geoms = 0;
		UInt8 streak = 0;							// frames covered in a row
		UInt8 kind = kNone;						// what it is, read once from its reference (kSkip: never tested)
		bool actor = false, partial = false, animated = false;
	};
	// Records by node, in one flat table (open addressing: one memory read finds a node's record). Stale entries are dropped when the
	// table is rebuilt, which happens only when it fills up.
	struct Slot { void* key; Record rec; };
	inline std::vector<Slot> Table;
	inline UInt32 TableMask = 0, TableCount = 0;
	inline UInt32 Hash(void* key) { UInt32 h = (UInt32)key; h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16; return h; }
	inline void Rebuild(UInt32 capacity, UInt32 keepAfter) {
		std::vector<Slot> old;
		old.swap(Table);
		Table.assign(capacity, Slot{ nullptr, Record() });
		TableMask = capacity - 1; TableCount = 0;
		for (Slot& s : old) {
			if (!s.key || s.rec.lastFrame < keepAfter) continue;
			UInt32 i = Hash(s.key) & TableMask;
			while (Table[i].key) i = (i + 1) & TableMask;
			Table[i] = s; TableCount++;
		}
	}
	inline Record& Find(void* key) {
		if (Table.empty()) Rebuild(8192, 0);
		UInt32 i = Hash(key) & TableMask;
		while (true) {
			Slot& s = Table[i];
			if (s.key == key) return s.rec;
			if (!s.key) break;
			i = (i + 1) & TableMask;
		}
		if ((TableCount + 1) * 2 > Table.size()) {	// half full: drop what was not met for 300 frames, grow if still more than a third full
			const UInt32 keep = NowFrame > 300 ? NowFrame - 300 : 0;
			Rebuild((UInt32)Table.size(), keep);
			if (TableCount * 3 > Table.size()) Rebuild((UInt32)Table.size() * 2, keep);
			return Find(key);
		}
		Table[i].key = key; Table[i].rec = Record(); TableCount++;
		return Table[i].rec;
	}
	inline int VertexBudget = 0;
	constexpr int kVertexBudget = 150000;

	inline const float kCorner[8][3] = { {0,0,0}, {1,0,0}, {1,1,0}, {0,1,0}, {0,0,1}, {1,0,1}, {1,1,1}, {0,1,1} };
	inline void AxisCorners(const float* mn, const float* mx, float (*out)[3]) {
		for (int k = 0; k < 8; ++k) for (int i = 0; i < 3; ++i) out[k][i] = kCorner[k][i] ? mx[i] : mn[i];
	}
	inline void OrientedCorners(const float* rot, const float* org, const float* lmn, const float* lmx, float (*out)[3]) {
		for (int k = 0; k < 8; ++k) {
			const float l[3] = { kCorner[k][0] ? lmx[0] : lmn[0], kCorner[k][1] ? lmx[1] : lmn[1], kCorner[k][2] ? lmx[2] : lmn[2] };
			for (int i = 0; i < 3; ++i) out[k][i] = org[i] + rot[i * 3 + 0] * l[0] + rot[i * 3 + 1] * l[1] + rot[i * 3 + 2] * l[2];
		}
	}
	inline void ToLocal(const float* rot, const float* org, const float* p, float* out) {
		const float d[3] = { p[0] - org[0], p[1] - org[1], p[2] - org[2] };
		for (int i = 0; i < 3; ++i) out[i] = rot[0 * 3 + i] * d[0] + rot[1 * 3 + i] * d[1] + rot[2 * 3 + i] * d[2];
	}
	inline void TransformedBox(const float* m, const float* o, const float* a, const float* b, float* mn, float* mx) {
		const float c[3] = { (a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f };
		const float e[3] = { (b[0] - a[0]) * 0.5f, (b[1] - a[1]) * 0.5f, (b[2] - a[2]) * 0.5f };
		for (int i = 0; i < 3; ++i) {
			const float* r = m + i * 3;
			const float ci = o[i] + r[0] * c[0] + r[1] * c[1] + r[2] * c[2];
			const float ei = std::fabs(r[0]) * e[0] + std::fabs(r[1]) * e[1] + std::fabs(r[2]) * e[2];
			mn[i] = ci - ei; mx[i] = ci + ei;
		}
	}
	inline float BoxVolume(const float* mn, const float* mx) { return (mx[0] - mn[0]) * (mx[1] - mn[1]) * (mx[2] - mn[2]); }
	inline float DistanceToBox(const float* p, const float* mn, const float* mx) {
		float d2 = 0.0f;
		for (int i = 0; i < 3; ++i) { const float v = p[i] < mn[i] ? mn[i] - p[i] : p[i] > mx[i] ? p[i] - mx[i] : 0.0f; d2 += v * v; }
		return std::sqrt(d2);
	}
	inline void CornerBox(const float (*c)[3], float* mn, float* mx) {
		for (int i = 0; i < 3; i++) mn[i] = mx[i] = c[0][i];
		for (int k = 1; k < 8; k++) for (int i = 0; i < 3; i++) { mn[i] = (std::min)(mn[i], c[k][i]); mx[i] = (std::max)(mx[i], c[k][i]); }
	}

	// A shape's extent in its own space from its vertices, measured once per mesh data.
	struct ModelBox { const float* verts; UInt16 count; float bound[4]; float mn[3], mx[3]; };
	inline std::unordered_map<void*, ModelBox> ModelBoxes;
	struct Shape {
		float mn[3], mx[3]; int geoms, visited; bool any;
		const float* rot; const float* org;
		float omn[3], omx[3], wmn[3], wmx[3]; bool tightAny, animated, partial;
	};
	inline bool ShapeModelBox(void* geo, float* mn, float* mx, Shape& s) {
		if (!IsKindOf(geo, Game::RTTI_NiTriBasedGeom) || At<void*>(geo, Game::Geo_SkinInstance)) return false;
		void* data = At<void*>(geo, Game::Geo_ModelData);
		if (!data) return false;
		const UInt16 n = At<UInt16>(data, Game::Data_Vertices);
		const float* v = At<const float*>(data, Game::Data_Vertex);
		if (!v || !n) return false;
		const float* bound = &At<float>(data, Game::Data_Bound);
		auto it = ModelBoxes.find(data);
		if (it != ModelBoxes.end() && it->second.verts == v && it->second.count == n && !memcmp(it->second.bound, bound, 16)) {
			for (int i = 0; i < 3; ++i) { mn[i] = it->second.mn[i]; mx[i] = it->second.mx[i]; }
			return true;
		}
		if (VertexBudget < n) { s.partial = true; return false; }
		VertexBudget -= n;
		for (int i = 0; i < 3; ++i) mn[i] = mx[i] = v[i];
		for (UInt32 k = 1; k < n; ++k)
			for (int i = 0; i < 3; ++i) { const float x = v[k * 3 + i]; if (x < mn[i]) mn[i] = x; if (x > mx[i]) mx[i] = x; }
		const float slack = bound[3] * 0.01f + 1.0f;	// the vertices must lie in the data's own bound sphere
		for (int i = 0; i < 3; ++i)
			if (!(mn[i] >= bound[i] - bound[3] - slack) || !(mx[i] <= bound[i] + bound[3] + slack)) return false;
		if (ModelBoxes.size() > 50000) ModelBoxes.clear();
		ModelBox& e = ModelBoxes[data];
		e.verts = v; e.count = n; memcpy(e.bound, bound, 16);
		for (int i = 0; i < 3; ++i) { e.mn[i] = mn[i]; e.mx[i] = mx[i]; }
		return true;
	}
	inline void Grow(bool& any, float* mn, float* mx, const float* bmn, const float* bmx) {
		for (int i = 0; i < 3; ++i) { mn[i] = any ? (std::min)(mn[i], bmn[i]) : bmn[i]; mx[i] = any ? (std::max)(mx[i], bmx[i]) : bmx[i]; }
		any = true;
	}
	inline void WalkShapes(void* object, int depth, Shape& s) {
		if (!object || depth > 32 || ++s.visited > 4096) return;
		if (At<UInt32>(object, Game::Ni_Flags) & 1u) return;	// APP_CULLED
		if (At<void*>(object, Game::Obj_Controllers)) s.animated = true;
		if (IsKindOf(object, Game::RTTI_NiNode)) {
			void** children = At<void**>(object, Game::Node_ChildBase);
			const UInt16 count = At<UInt16>(object, Game::Node_ChildSize);
			for (UInt16 i = 0; children && i < count; ++i) WalkShapes(children[i], depth + 1, s);
		}
		else if (IsKindOf(object, Game::RTTI_NiGeometry)) {
			++s.geoms;
			const float* b = At<const float*>(object, Game::Ni_WorldBound);
			if (!b || !(b[3] > 0.0f)) return;
			const float smn[3] = { b[0] - b[3], b[1] - b[3], b[2] - b[3] }, smx[3] = { b[0] + b[3], b[1] + b[3], b[2] + b[3] };
			Grow(s.any, s.mn, s.mx, smn, smx);
			if (!s.rot) return;
			float amn[3], amx[3], wmn[3], wmx[3], lmn[3], lmx[3];
			if (ShapeModelBox(object, amn, amx, s)) {
				const float* gr = &At<float>(object, Game::Ni_WorldRotate);
				const float* gt = &At<float>(object, Game::Ni_WorldTranslate);
				const float gs = At<float>(object, Game::Ni_WorldScale);
				float mw[9], ml[9], ol[3];
				for (int k = 0; k < 9; ++k) mw[k] = gr[k] * gs;
				for (int i = 0; i < 3; ++i)
					for (int j = 0; j < 3; ++j) ml[i * 3 + j] = s.rot[i] * mw[j] + s.rot[3 + i] * mw[3 + j] + s.rot[6 + i] * mw[6 + j];
				ToLocal(s.rot, s.org, gt, ol);
				TransformedBox(mw, gt, amn, amx, wmn, wmx);
				TransformedBox(ml, ol, amn, amx, lmn, lmx);
			}
			else {
				float c[3];
				ToLocal(s.rot, s.org, b, c);
				for (int i = 0; i < 3; ++i) { wmn[i] = smn[i]; wmx[i] = smx[i]; lmn[i] = c[i] - b[3]; lmx[i] = c[i] + b[3]; }
			}
			bool any = s.tightAny;
			Grow(any, s.wmn, s.wmx, wmn, wmx);
			Grow(s.tightAny, s.omn, s.omx, lmn, lmx);
		}
	}

	// The tightest box that holds the whole object: the shapes' bounds, or their vertices along the world axes or the object's own.
	inline void BuildBox(void* node, const float* bound, Record& rec, bool tree) {
		S.boxesBuilt += 1;
		if (tree) {	// the bound's cube plus room for the leaf cards
			Shape s{};
			WalkShapes(node, 0, s);
			rec.geoms = (UInt16)(std::min)(s.geoms, 65535);
			const float reach = bound[3] * 1.2f + 32.0f;
			const float mn[3] = { bound[0] - reach, bound[1] - reach, bound[2] - reach }, mx[3] = { bound[0] + reach, bound[1] + reach, bound[2] + reach };
			AxisCorners(mn, mx, rec.corner);
			return;
		}
		const float* rot = &At<float>(node, Game::Ni_WorldRotate);
		const float* org = &At<float>(node, Game::Ni_WorldTranslate);
		bool rotation = true;
		for (int i = 0; i < 3 && rotation; ++i)
			for (int j = 0; j < 3; ++j) {
				const float d = rot[i] * rot[j] + rot[3 + i] * rot[3 + j] + rot[6 + i] * rot[6 + j];
				if (!(std::fabs(d - (i == j ? 1.0f : 0.0f)) < 0.001f)) { rotation = false; break; }
			}
		Shape s{};
		if (rotation) { s.rot = rot; s.org = org; }
		WalkShapes(node, 0, s);
		rec.geoms = (UInt16)(std::min)(s.geoms, 65535);
		rec.animated = s.animated;
		float mn[3], mx[3];
		for (int i = 0; i < 3; ++i) {
			const float lo = bound[i] - bound[3], hi = bound[i] + bound[3];
			mn[i] = s.any ? (std::max)(s.mn[i], lo) : lo;
			mx[i] = s.any ? (std::min)(s.mx[i], hi) : hi;
			if (mx[i] < mn[i]) { mn[i] = lo; mx[i] = hi; }
		}
		float volume = BoxVolume(mn, mx);
		bool oriented = false;
		float lmn[3], lmx[3];
		if (s.tightAny && !s.animated && !s.partial) {
			float wmn[3], wmx[3], c[3];
			bool axisOk = true, localOk = true;
			ToLocal(rot, org, bound, c);
			for (int i = 0; i < 3; ++i) {
				wmn[i] = (std::max)(s.wmn[i], mn[i]) - kTightBoxMargin; wmx[i] = (std::min)(s.wmx[i], mx[i]) + kTightBoxMargin;
				lmn[i] = (std::max)(s.omn[i], c[i] - bound[3]) - kTightBoxMargin; lmx[i] = (std::min)(s.omx[i], c[i] + bound[3]) + kTightBoxMargin;
				axisOk = axisOk && wmn[i] <= wmx[i];
				localOk = localOk && lmn[i] <= lmx[i];
			}
			if (axisOk && BoxVolume(wmn, wmx) < volume) { for (int i = 0; i < 3; ++i) { mn[i] = wmn[i]; mx[i] = wmx[i]; } volume = BoxVolume(wmn, wmx); }
			if (localOk && BoxVolume(lmn, lmx) < volume * 0.98f) oriented = true;
		}
		if (oriented) OrientedCorners(rot, org, lmn, lmx, rec.corner);
		else AxisCorners(mn, mx, rec.corner);
		rec.partial = s.partial;	// measured with the frame's vertex budget spent: built again next time
		if (!rec.geoms) rec.geoms = 1;
	}

	// A shadow caster (bound sphere: centre c, radius r) whose shadow falls along dir (unit) for at most length units: true when the
	// whole volume it sweeps is covered, so its shadow can only land on hidden surfaces (nor on air in front of a visible one). Only for
	// shadow maps drawn fresh this frame (ShadowManager::SunOcclusionMask). Mode 2 counts it but never says yes.
	inline Record* FindExisting(void* key) {
		if (Table.empty() || !key) return nullptr;
		for (UInt32 i = Hash(key) & TableMask;; i = (i + 1) & TableMask) {
			Slot& s = Table[i];
			if (s.key == key) return &s.rec;
			if (!s.key) return nullptr;
		}
	}

	// node: the caster's root (its record from the main view's test, when there is one, gives its tight box; else its bound's cube).
	inline bool SweptCovered(void* node, const float* c, float r, const float* dir, float length) {
		if (!Valid || Mode == 0) return false;
		LARGE_INTEGER t0; if (GpuTimer::Enabled) QueryPerformanceCounter(&t0);
		S.sunCasters += 1;
		float bmn[3], bmx[3];
		// only casters the main view hides already (last frame): one in view casts where it is seen, and testing every caster cost
		// more than it saved (bench 2026-11-30: 3 of 100 left out in Freeside for 0.05 ms)
		const Record* rec = FindExisting(node);
		if (!rec || !rec->geoms || rec->kind == kMoving || rec->kind == kSkip || rec->kind == kNone || NowFrame - rec->lastFrame > 2 || rec->streak < 2) {
			if (GpuTimer::Enabled) S.sunMs += MsSince(t0);
			return false;
		}
		for (int i = 0; i < 3; i++) { bmn[i] = rec->mn[i]; bmx[i] = rec->mx[i]; }
		S.sunTight += 1;
		// the sweep in up to 8 pieces, each the axis box of its stretch plus the radius (one box of a long, sloping sweep takes in sky):
		// all must be covered; the caster itself first, so a caster in view stops at once
		const int pieces = (std::max)(1, (std::min)(8, (int)std::ceil(length / (std::max)(2.0f * r, 1.0f))));
		bool covered = true;
		for (int k = 0; k < pieces && covered; k++) {
			float mn[3], mx[3], corner[8][3];
			const float a = length * (float)k / (float)pieces, b = length * (float)(k + 1) / (float)pieces;
			for (int i = 0; i < 3; i++) {
				const float p = dir[i] * a, q = dir[i] * b;
				mn[i] = bmn[i] + (std::min)(p, q); mx[i] = bmx[i] + (std::max)(p, q);
			}
			if (DistanceToBox(Now.pos, mn, mx) < kNearDistance) { covered = false; S.sunNear += 1; break; }
			AxisCorners(mn, mx, corner);
			covered = Covered(corner);
			if (!covered && k == 0) S.sunSelfSeen += 1;
		}
		if (covered) S.sunHidden += 1;
		if (GpuTimer::Enabled) S.sunMs += MsSince(t0);
		return covered && Mode == 1;
	}

	// Visible things are tested every 3rd frame (spread over the frames by node), covered or hidden ones every frame: something newly
	// covered is hidden 1-2 frames later than it could be, never shown late (the old plugin's scheduler did the same, every 4th frame).
	inline bool TestDue(void* node, const Record& rec) { return rec.streak > 0 || ((Hash(node) + NowFrame) % 3u) == 0; }
	inline std::vector<float> HiddenBoxes[4];		// the boxes hidden in each frame of the ring (8 corners each; F10 frames only)
	inline UInt32 HiddenFrame[4] = {};
	inline bool Decide(Record& rec, bool covered, double& tested, double& hidden) {
		if (rec.lastTested == NowFrame) return rec.streak >= 2 && Mode == 1;	// met twice in a frame: the same answer
		if (rec.lastTested + 1 != NowFrame) rec.streak = 0;	// not tested last frame: the count starts again
		rec.lastTested = NowFrame;
		tested += 1;
		rec.streak = covered ? (UInt8)(std::min)(rec.streak + 1, 250) : 0;
		if (rec.streak >= 2 && Mode == 1 && GpuTimer::Enabled) {
			std::vector<float>& v = HiddenBoxes[NowFrame & 3];
			if (HiddenFrame[NowFrame & 3] != NowFrame) { v.clear(); HiddenFrame[NowFrame & 3] = NowFrame; }
			v.insert(v.end(), &rec.corner[0][0], &rec.corner[0][0] + 24);
			v.push_back((float)rec.kind);
		}
		const bool hide = rec.streak >= 2;
		if (hide) hidden += 1;
		return hide && Mode == 1;
	}

	// What a fade node is, from its reference (read once per identity): kSkip for what is never hidden.
	inline UInt8 Classify(void* node, void* ref, bool tree, bool& actor) {
		const UInt8 refType = At<UInt8>(ref, Game::Form_Type);
		void* base = At<void*>(ref, Game::Ref_Base);
		const UInt8 baseType = base ? At<UInt8>(base, Game::Form_Type) : 0;
		const UInt32 mult = At<UInt32>(node, Game::Fade_MultType);
		actor = (refType == Game::kCharacter || refType == Game::kCreature);
		if (actor) return (ref == *(void**)Game::PlayerPtr || mult == Game::kLodBodyPart) ? kSkip : kMoving;
		if (baseType == Game::kDOOR || baseType == Game::kACTI || baseType == Game::kTACT || baseType == Game::kTERM) return kMoving;
		if ((refType >= Game::kMissile && refType <= Game::kFlame) || refType == Game::kContBeam || baseType == Game::kLIGH || baseType == Game::kPWAT ||
			mult == Game::kLodActors || mult == Game::kLodBodyPart || mult == Game::kLodMenu || mult == Game::kLodInvisible) return kSkip;
		return tree ? kTree : kObject;
	}

	// BSFadeNode / BSTreeNode::OnVisible of the main view: true = skip it this frame.
	inline bool CollectFade(void* node, bool tree) {
		void* ref = At<void*>(node, Game::Fade_LinkedRef);
		if (!ref) return false;
		const float* bound = At<const float*>(node, Game::Ni_WorldBound);
		if (!bound || !(bound[3] > 0.0f) || (At<UInt32>(node, Game::Ni_Flags) & 1u)) return false;
		Record& rec = Find(node);
		const float* pos = &At<float>(node, Game::Ni_WorldTranslate);
		const float scale = At<float>(node, Game::Ni_WorldScale);
		const bool same = rec.kind != kNone && rec.ref == ref &&
			(rec.kind == kMoving || (rec.scale == scale && rec.pos[0] == pos[0] && rec.pos[1] == pos[1] && rec.pos[2] == pos[2]));
		if (!same) {
			rec = Record();
			rec.ref = ref; rec.scale = scale; rec.pos[0] = pos[0]; rec.pos[1] = pos[1]; rec.pos[2] = pos[2];
			rec.kind = Classify(node, ref, tree, rec.actor);
		}
		rec.lastFrame = NowFrame;
		if (rec.kind == kSkip) return false;
		if (rec.kind == kMoving) {	// NPCs, doors, activators: the box follows them (the bound plus a margin, every frame)
			if (rec.actor && bound[3] >= 10000.0f) return false;
			if (!rec.actor && !(bound[3] >= kMinRadius)) { S.smallObj += 1; return false; }
			if (!(At<float>(node, Game::Fade_Alpha) >= 0.999f)) { S.fading += 1; return false; }
			const float r = bound[3], m = rec.actor ? r * 0.1f + 24.0f : r * 0.05f + 16.0f;
			for (int i = 0; i < 3; i++) { rec.mn[i] = bound[i] - r - m; rec.mx[i] = bound[i] + r + m; }
			AxisCorners(rec.mn, rec.mx, rec.corner);
			S.moving += 1;
			if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
			double dummy = 0;
			if (!TestDue(node, rec)) { S.skippedTests += 1; return false; }
			return Decide(rec, Covered(rec.corner), dummy, S.movingHidden);
		}
		if (!(bound[3] >= kMinRadius)) { S.smallObj += 1; return false; }
		// a fade node is hidden only once it has faded in (the RT scene walk skips fade alpha 0); trees' alpha is not the game's
		if (!tree && !(At<float>(node, Game::Fade_Alpha) >= 0.999f)) { S.fading += 1; return false; }
		const bool boundMoved = rec.geoms && (std::fabs(bound[0] - rec.bound[0]) > 1.0f || std::fabs(bound[1] - rec.bound[1]) > 1.0f ||
			std::fabs(bound[2] - rec.bound[2]) > 1.0f || std::fabs(bound[3] - rec.bound[3]) > (std::max)(1.0f, rec.bound[3] * 0.01f));
		if (!rec.geoms || rec.partial || (boundMoved && !rec.animated)) {
			if (boundMoved) S.rebuiltBound += 1;
			BuildBox(node, bound, rec, tree);
			CornerBox(rec.corner, rec.mn, rec.mx);
			for (int i = 0; i < 4; i++) rec.bound[i] = bound[i];
		}
		if (rec.animated) {	// moving parts (controllers): the bound's cube as it is now, every frame
			S.animated += 1;
			for (int i = 0; i < 3; i++) { rec.mn[i] = bound[i] - bound[3]; rec.mx[i] = bound[i] + bound[3]; }
			AxisCorners(rec.mn, rec.mx, rec.corner);
		}
		if (tree) S.trees += 1; else { S.objects += 1; S.objGeoms += rec.geoms; }
		if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
		if (!TestDue(node, rec)) { S.skippedTests += 1; return false; }
		const bool covered = Covered(rec.corner);
		const bool skip = tree ? Decide(rec, covered, S.objTested, S.treesHidden) : Decide(rec, covered, S.objTested, S.objHidden);
		if (!tree && rec.streak >= 2) S.objHiddenGeoms += rec.geoms;
		return skip;
	}

	typedef bool(__thiscall* WithinFrustum_t)(void*, void*);
	// BSMultiBoundNode::OnVisible of the main view: land quadrants, grass groups, distant terrain LOD chunks (their AABBs).
	inline bool CollectMultiBound(void* node, void* culler) {
		void* mb = At<void*>(node, Game::MBNode_MultiBound);
		void* shape = mb ? At<void*>(mb, Game::MB_Shape) : nullptr;
		const UInt16 children = At<UInt16>(node, Game::Node_ChildSize);
		if (!shape || !children || *(UInt32*)shape != Game::Vtbl_MBAABB) return false;
		const float* c = &At<float>(shape, Game::MBAABB_Center);
		const float* h = &At<float>(shape, Game::MBAABB_HalfExtents);
		if (!(h[0] > 0.0f && h[1] > 0.0f && h[2] >= 0.0f && h[0] < 1.0e6f && h[1] < 1.0e6f && h[2] < 1.0e6f)) return false;
		void* child = *At<void**>(node, Game::Node_ChildBase);
		UInt8 kind = kNone;
		if (children == 1 && h[0] == 1024.0f && h[1] == 1024.0f && child && IsKindOf(child, Game::RTTI_NiGeometry)) kind = kLand;	// a land quadrant
		else if (children == 1 && child && NameIs(At<void*>(node, Game::Ni_Parent), "Grass") && strcmp(RttiName(child), "TallGrassTriStrips") == 0) kind = kGrass;
		else {
			void* p = At<void*>(node, Game::Ni_Parent);
			for (int i = 0; p && i < 4 && !kind; ++i, p = At<void*>(p, Game::Ni_Parent)) if (NameIs(p, "LandLOD")) kind = kLod;
		}
		if (!kind) return false;
		// the game's own view test first (what OnVisible itself does): nothing outside the view is tested
		if (!(*(WithinFrustum_t**)shape)[Game::VSlot_MBShapeWithinFrustum](shape, (char*)culler + Game::Culler_Planes)) return false;
		Record& rec = Find(node);
		if (rec.lastFrame == 0 || rec.kind != kind || rec.pos[0] != c[0] || rec.pos[1] != c[1] || rec.pos[2] != c[2] || rec.half[0] != h[0] || rec.half[1] != h[1] || rec.half[2] != h[2]) {
			rec = Record();
			rec.kind = kind; rec.geoms = 1;
			for (int i = 0; i < 3; ++i) { rec.pos[i] = c[i]; rec.half[i] = h[i]; }
			float mn[3], mx[3];
			for (int i = 0; i < 3; ++i) {
				const float m = kind == kGrass ? 32.0f : (i == 2 ? 32.0f : 0.0f);	// grass sways; land: its height range plus a margin
				mn[i] = c[i] - h[i] - m; mx[i] = c[i] + h[i] + m;
			}
			AxisCorners(mn, mx, rec.corner);
			for (int i = 0; i < 3; ++i) { rec.mn[i] = mn[i]; rec.mx[i] = mx[i]; }
		}
		rec.lastFrame = NowFrame;
		double& seen = kind == kLand ? S.land : kind == kGrass ? S.grass : S.lod;
		double& hidden = kind == kLand ? S.landHidden : kind == kGrass ? S.grassHidden : S.lodHidden;
		seen += 1;
		if (DistanceToBox(Now.pos, rec.mn, rec.mx) < kNearDistance) { S.nearCam += 1; rec.streak = 0; return false; }
		double dummy = 0;
		if (!TestDue(node, rec)) { S.skippedTests += 1; return false; }
		return Decide(rec, Covered(rec.corner), dummy, hidden);
	}

	inline bool SafeCollectFade(void* node, bool tree) {
		__try { return CollectFade(node, tree); }
		__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the objects' test"); return false; }
	}
	inline bool SafeCollectMultiBound(void* node, void* culler) {
		__try { return CollectMultiBound(node, culler); }
		__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the land / grass test"); return false; }
	}
	inline void SafeBeginMain(NiCamera* camera) {
		__try { BeginMain(camera); }
		__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the grid's read back"); Valid = false; Mode = 0; }
	}

	// The false-cull check (F10 frames): the boxes frame SrcFrame hid, tested against that frame's own grid in its own view (the levels are
	// rebuilt right after by BeginMain for now's view).
	inline void CheckFalseCulls() {
		const UInt32 slot = SrcFrame & 3;
		if (HiddenFrame[slot] != SrcFrame || HiddenBoxes[slot].empty()) return;
		const bool valid = Valid, inGrid = InGridView, aim = SameAim;
		LevelSizes(SrcW, SrcH);
		float* dst = Level[0].data();
		for (UINT k = 0; k < SrcW * SrcH; k++) dst[k] = SrcAll[k];	// actors count here: in that frame they hid what was behind them
		BuildMips();
		const View saved = TestView;
		SetProjection(SrcView);
		Valid = true; InGridView = true; SameAim = true; Checking = true;
		const std::vector<float>& v = HiddenBoxes[slot];
		S.checkFrames += 1;
		for (size_t i = 0; i + 25 <= v.size(); i += 25) {
			S.checked += 1;
			const float (*c)[3] = (const float (*)[3])&v[i];
			if (Covered(c)) continue;
			S.falseCulls += 1;
			if (FalseLogs < 12 && SrcFrame > 600) {	// (steady state: not the arrival's loading)	// what it was: its kind, size, nearest depth, and the farthest occluder over it in its own frame
				FalseLogs++;
				float mn[3], mx[3], zmin = 1e30f, umin = 1e9f, umax = -1e9f, wmin = 1e9f, wmax = -1e9f;
				CornerBox(c, mn, mx);
				for (int k = 0; k < 8; k++) {
					const float d0 = c[k][0] - SrcView.pos[0], d1 = c[k][1] - SrcView.pos[1], d2 = c[k][2] - SrcView.pos[2];
					const float z = d0 * SrcView.fwd[0] + d1 * SrcView.fwd[1] + d2 * SrcView.fwd[2];
					const float iz = 1.0f / (std::max)(z, 1.0f);
					const float u = (d0 * SrcView.side[0] + d1 * SrcView.side[1] + d2 * SrcView.side[2]) * iz * Su + Ou;
					const float w = (d0 * SrcView.up[0] + d1 * SrcView.up[1] + d2 * SrcView.up[2]) * iz * Sw + Ow;
					zmin = (std::min)(zmin, z); umin = (std::min)(umin, u); umax = (std::max)(umax, u); wmin = (std::min)(wmin, w); wmax = (std::max)(wmax, w);
				}
				float worst = 0.0f;
				for (int y = (std::max)((int)wmin, 0); y <= (std::min)((int)wmax, (int)SrcH - 1); y++)
					for (int x = (std::max)((int)umin, 0); x <= (std::min)((int)umax, (int)SrcW - 1); x++) worst = (std::max)(worst, SrcAll[y * SrcW + x]);
				Logger::Log("UNOFFICIAL Occlusion false cull (frame %u): kind %d, box %.0f x %.0f x %.0f at (%.0f, %.0f, %.0f), nearest z %.0f, cells %.1f-%.1f x %.1f-%.1f, farthest occluder there %.0f",
					SrcFrame, (int)v[i + 24], mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2], (mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f,
					zmin, umin, umax, wmin, wmax, worst);
			}
		}
		Valid = valid; InGridView = inGrid; SameAim = aim; TestView = saved; Checking = false;
		HiddenBoxes[slot].clear();
	}

	// ---- the hooks ----
	typedef void(__cdecl* Accumulate_t)(void*, void*, void*);
	typedef void(__thiscall* OnVisible_t)(void*, void*);
	inline Accumulate_t OrigAccumulate = nullptr;
	inline OnVisible_t OrigFade = nullptr, OrigTree = nullptr, OrigMultiBound = nullptr;
	inline bool InMain = false;
	inline void* MainCuller = nullptr;
	inline int FadeDepth = 0;
	inline LARGE_INTEGER TestStart = {};

	inline bool Active(void* culler) { return InMain && culler == MainCuller && !Faulted && GetCurrentThreadId() == MainThread; }

	// The tests' own CPU time, measured only while F10 profiling is on (two QPC reads a test).
	struct TestTimer {
		bool on; LARGE_INTEGER t0;
		TestTimer() : on(GpuTimer::Enabled) { if (on) QueryPerformanceCounter(&t0); }
		~TestTimer() { if (on) S.testMs += MsSince(t0); }
	};
	inline bool TimedFade(void* node, bool tree) { TestTimer t; return SafeCollectFade(node, tree); }
	inline bool TimedMultiBound(void* node, void* culler) { TestTimer t; return SafeCollectMultiBound(node, culler); }

	inline void __cdecl AccumulateHook(void* camera, void* scene, void* culler) {
		const bool main = GetCurrentThreadId() == MainThread && camera && !Faulted && !GridFailed && GridPass;
		if (main) {
			SafeBeginMain((NiCamera*)camera);
			if (Now.valid && Mode != 0) {	// the shadow maps' camera was another one (VATS, kill cam, a camera set late): this frame again for this one
				View v = {};
				ReadCamera((NiCamera*)camera, v);
				const float dx = v.pos[0] - Now.pos[0], dy = v.pos[1] - Now.pos[1], dz = v.pos[2] - Now.pos[2];
				const float dot = v.fwd[0] * Now.fwd[0] + v.fwd[1] * Now.fwd[1] + v.fwd[2] * Now.fwd[2];
				if (dx * dx + dy * dy + dz * dz > 0.25f || dot < 0.99999f || v.l != Now.l || v.t != Now.t) {
					S.camMismatch += 1;
					if (CamLogs < 5) {
						CamLogs++;
						Logger::Log("UNOFFICIAL Occlusion: the main view's camera differs from the shadow maps' (frame %u): moved %.3f, forward dot %.7f, frustum l %.5f / %.5f, t %.5f / %.5f, near %.3f / %.3f",
							NowFrame, std::sqrt(dx * dx + dy * dy + dz * dz), dot, v.l, Now.l, v.t, Now.t, v.n, Now.n);
					}
					__try { BeginMain((NiCamera*)camera, true); }
					__except (EXCEPTION_EXECUTE_HANDLER) { OnFault("the grid's read back"); Valid = false; Mode = 0; }
				}
			}
			InMain = Mode != 0;
			MainCuller = culler;
			FadeDepth = 0;
			VertexBudget = kVertexBudget;
		}
		OrigAccumulate(camera, scene, culler);
		InMain = false;
	}
	inline void __fastcall FadeOnVisibleHook(void* node, void*, void* culler) {
		if (Active(culler)) {
			if (FadeDepth == 0 && TimedFade(node, false)) return;
			++FadeDepth; OrigFade(node, culler); --FadeDepth;
			return;
		}
		OrigFade(node, culler);
	}
	inline void __fastcall TreeOnVisibleHook(void* node, void*, void* culler) {
		if (Active(culler)) {
			if (FadeDepth == 0 && TimedFade(node, true)) return;
			++FadeDepth; OrigTree(node, culler); --FadeDepth;
			return;
		}
		OrigTree(node, culler);
	}
	inline void __fastcall MultiBoundOnVisibleHook(void* node, void*, void* culler) {
		if (Active(culler) && FadeDepth == 0 && TimedMultiBound(node, culler)) return;
		OrigMultiBound(node, culler);
	}

	inline UInt32 ReplaceVirtual(UInt32 slot, void* fn) {
		const UInt32 previous = *(UInt32*)slot;
		SafeWrite32(slot, (UInt32)fn);
		return previous;
	}

	// Hooks.cpp at startup (always: the hooks pass straight through while the setting is 0).
	inline void Install() {
		if (Installed) return;
		MainThread = GetCurrentThreadId();
		const UInt32 site = Game::Call_MainAccumulate;
		if (*(UInt8*)site != 0xE8) { Logger::Log("UNOFFICIAL Occlusion: %08X is not a call (another plugin?): not hooked, occlusion culling off", site); GridFailed = true; return; }
		const UInt32 target = site + 5 + *(SInt32*)(site + 1);
		OrigAccumulate = (Accumulate_t)target;
		WriteRelCall(site, (UInt32)&AccumulateHook);
		OrigFade = (OnVisible_t)ReplaceVirtual(Game::Vtbl_FadeOnVisible, (void*)&FadeOnVisibleHook);
		OrigTree = (OnVisible_t)ReplaceVirtual(Game::Vtbl_TreeOnVisible, (void*)&TreeOnVisibleHook);
		OrigMultiBound = (OnVisible_t)ReplaceVirtual(Game::Vtbl_MultiBoundOnVisible, (void*)&MultiBoundOnVisibleHook);
		Installed = true;
		Logger::Log("UNOFFICIAL Occlusion: hooked the main gathering %08X -> %08X%s, BSFadeNode::OnVisible -> %08X%s, BSTreeNode::OnVisible -> %08X%s, BSMultiBoundNode::OnVisible -> %08X%s",
			site, target, target == Game::Fn_AccumulateScene ? "" : " (another plugin's)",
			(UInt32)OrigFade, (UInt32)OrigFade == Game::Fn_FadeOnVisible ? "" : " (another plugin's)",
			(UInt32)OrigTree, (UInt32)OrigTree == Game::Fn_TreeOnVisible ? "" : " (another plugin's)",
			(UInt32)OrigMultiBound, (UInt32)OrigMultiBound == Game::Fn_MultiBoundOnVisible ? "" : " (another plugin's)");
	}

	// Once a frame (Render.cpp, the frame's end): forget nodes not met for a while; the log block.
	inline void OnFrameEnd() {
		const UInt32 f = DeferredDepth::FrameNumber();
		if (S.frames < 300) return;
		if (GpuTimer::Enabled) {
			const double n = S.frames;
			Logger::Log("OCCLUSION %.0f frames (mode %d): grid %ux%u read back, usable %.0f%% of frames (camera still %.0f%%), %.1f frames old; copies late %.2f a frame | CPU a frame: lock + copy %.3f ms (worst %.2f, %.0f over 0.5 ms), "
				"reproject %.3f ms, copy call %.3f ms, the tests %.3f ms (%.0f box tests, %.0f visible ones not due)",
				n, Mode, SrcW, SrcH, 100.0 * S.validFrames / n, 100.0 * S.stillFrames / n, S.validFrames ? S.age / S.validFrames : 0.0, S.late / n, S.lockMs / n, S.lockMax, S.lockSlow,
				S.validFrames ? S.reprojectMs / S.validFrames : 0.0, S.gridFrames ? S.copyMs / S.gridFrames : 0.0, S.testMs / n, S.tests / n, S.skippedTests / n);
			Logger::Log("OCCLUSION per frame: objects %.1f tested, %.1f covered (%.0f of %.0f shapes) | trees %.1f, %.1f covered | NPCs and doors %.1f, %.1f covered | "
				"land quadrants %.1f, %.1f covered | grass groups %.1f, %.1f covered | terrain LOD %.1f, %.1f covered | not tested: near %.1f, small %.1f, fading in %.1f, off view %.1f | boxes built %.1f",
				S.objTested / n, S.objHidden / n, S.objHiddenGeoms / n, S.objGeoms / n, S.trees / n, S.treesHidden / n, S.moving / n, S.movingHidden / n,
				S.land / n, S.landHidden / n, S.grass / n, S.grassHidden / n, S.lod / n, S.lodHidden / n, S.nearCam / n, S.smallObj / n, S.fading / n, S.offView / n, S.boxesBuilt / n);
			Logger::Log("OCCLUSION checks: false culls %.0f of %.0f hidden boxes re-tested against their own frame's grid (%.0f frames) | camera differed from the shadow maps' %.0f frames | "
				"grid from another place dropped %.0f | still frames with two grids %.0f | boxes rebuilt for a moved bound %.1f a frame, moving-part objects %.1f a frame",
				S.falseCulls, S.checked, S.checkFrames, S.camMismatch, S.placeChanged, S.stableFrames, S.rebuiltBound / n, S.animated / n);
			Logger::Log("OCCLUSION sun shadow casters per frame (fresh cascades): %.1f met, %.1f hidden in the main view and tested, %.1f left out (their shadow falls only on hidden ground); kept: %.1f in view themselves, %.1f near, the rest by their shadow's sweep; %.3f ms",
				S.sunCasters / n, S.sunTight / n, S.sunHidden / n, S.sunSelfSeen / n, S.sunNear / n, S.sunMs / n);
		}
		S = Stats();
	}
}
