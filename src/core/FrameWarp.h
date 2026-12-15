#pragma once
// UNOFFICIAL 2026-12-16: NVIDIA Reflex 2 Frame Warp ([Shaders.TAA.FrameWarp]) controller for Fallout: New Vegas.
// Captures late hardware mouse deltas via a private HWND_MESSAGE Raw Input sink (non-destructive alongside FNV's DirectInput8
// and ImGui's mouse hook), auto-calibrates rad/count against TheRenderManager->InvViewMatrix camera turns, guards against menus,
// Pip-Boy, VATS, dialogue, cutscenes, and camera locks, and submits a late reprojection pass to NvrDlssHelper.exe (NGX feature 15)
// right after post-tonemap EffectChain finishes and right before FNV draws the HUD.

#include "FrameWarpMath.h"
#include "Upscaler.h"
#include "ImGuiManager.h"
#include "RenderRect.h"
#include "DeferredFirstPerson.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace FrameWarp {

	namespace detail {
		inline HWND sMsgHwnd = nullptr;
		inline DWORD sMsgThreadId = 0;
		inline bool sRawInputInitTried = false;
		inline bool sRawInputReady = false;

		// Atomics for safe cross-thread handoff between mouse poll and render (README Trap #5).
		inline std::atomic<int64_t> sRawAccumX{ 0 };
		inline std::atomic<int64_t> sRawAccumY{ 0 };
		inline std::atomic<int64_t> sBaseRawX{ 0 };
		inline std::atomic<int64_t> sBaseRawY{ 0 };
		inline std::atomic<int64_t> sConsumedDX{ 0 };
		inline std::atomic<int64_t> sConsumedDY{ 0 };

		inline FrameWarpMath::MouseCalibrator sCalib;
		inline bool sHasPrevCam = false;
		inline float sPrevRight[3] = { 1.0f, 0.0f, 0.0f };
		inline float sPrevUp[3]    = { 0.0f, 0.0f, 1.0f };
		inline float sPrevFwd[3]   = { 0.0f, 1.0f, 0.0f };
		inline UInt64 sWarpedFrames = 0;
		inline UInt64 sSkippedZeroFrames = 0;
		inline UInt64 sLastLogFrame = 0;

		inline void DrainRawInputOnOwnerThread() {
			if (!sRawInputReady || !sMsgHwnd || GetCurrentThreadId() != sMsgThreadId) return;
			MSG msg = {};
			uint8_t buf[128];
			// Pull ONLY WM_INPUT from our private message-only window so we never trigger game WndProc / WM_PAINT.
			while (PeekMessageW(&msg, sMsgHwnd, WM_INPUT, WM_INPUT, PM_REMOVE)) {
				if (msg.message == WM_QUIT) {
					// README Trap #7: PeekMessage returns WM_QUIT regardless of filter; always repost it.
					PostQuitMessage((int)msg.wParam);
					break;
				}
				UINT sz = sizeof(buf);
				if (GetRawInputData((HRAWINPUT)msg.lParam, RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1) {
					const RAWINPUT* ri = reinterpret_cast<const RAWINPUT*>(buf);
					if (ri->header.dwType == RIM_TYPEMOUSE && (ri->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
						if (ri->data.mouse.lLastX) sRawAccumX.fetch_add(ri->data.mouse.lLastX, std::memory_order_relaxed);
						if (ri->data.mouse.lLastY) sRawAccumY.fetch_add(ri->data.mouse.lLastY, std::memory_order_relaxed);
					}
				}
			}
		}

		inline void EnsureRawInputInit() {
			if (sRawInputInitTried) return;
			sRawInputInitTried = true;
			sMsgHwnd = CreateWindowExW(0, L"Static", L"NvrFrameWarpRawInput", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
			if (!sMsgHwnd) {
				Logger::Log("UNOFFICIAL FrameWarp: could not create private HWND_MESSAGE sink (Win32 error %lu); late mouse warp unavailable.", GetLastError());
				return;
			}
			sMsgThreadId = GetCurrentThreadId();
			RAWINPUTDEVICE rid = {};
			rid.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
			rid.usUsage     = 0x02; // HID_USAGE_GENERIC_MOUSE
			rid.dwFlags     = RIDEV_INPUTSINK;
			rid.hwndTarget  = sMsgHwnd;
			if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
				Logger::Log("UNOFFICIAL FrameWarp: RegisterRawInputDevices failed (Win32 error %lu); late mouse warp unavailable.", GetLastError());
				DestroyWindow(sMsgHwnd);
				sMsgHwnd = nullptr;
				return;
			}
			sRawInputReady = true;
			Logger::Log("UNOFFICIAL FrameWarp: private Raw Input mouse sink active on thread %lu.", (unsigned long)sMsgThreadId);
		}
	} // namespace detail

	// Called from ImGuiManager's DirectInput8 GetDeviceState hook when the game (not ImGui) receives mouse counts.
	inline void OnGameMousePoll(LONG diDX, LONG diDY) {
		detail::DrainRawInputOnOwnerThread();
		detail::sBaseRawX.store(detail::sRawAccumX.load(std::memory_order_relaxed), std::memory_order_relaxed);
		detail::sBaseRawY.store(detail::sRawAccumY.load(std::memory_order_relaxed), std::memory_order_relaxed);
		if (diDX) detail::sConsumedDX.fetch_add(diDX, std::memory_order_relaxed);
		if (diDY) detail::sConsumedDY.fetch_add(diDY, std::memory_order_relaxed);
	}

	inline void Shutdown() {
		if (detail::sMsgHwnd && GetCurrentThreadId() == detail::sMsgThreadId) {
			RAWINPUTDEVICE rid = {};
			rid.usUsagePage = 0x01;
			rid.usUsage     = 0x02;
			rid.dwFlags     = RIDEV_REMOVE;
			rid.hwndTarget  = nullptr;
			RegisterRawInputDevices(&rid, 1, sizeof(rid));
			DestroyWindow(detail::sMsgHwnd);
		}
		detail::sMsgHwnd = nullptr;
		detail::sRawInputReady = false;
		detail::sRawInputInitTried = false;
		detail::sCalib.Reset();
		detail::sHasPrevCam = false;
	}

	// Called right after post-tonemap EffectChain ends (hudless world picture in RenderTarget, before HUD drawing).
	inline void Render(IDirect3DDevice9* Device, IDirect3DSurface9* RenderTarget) {
		if (!Device || !RenderTarget || !TheSettingManager || !TheRenderManager || !TheShaderManager) return;

		static const char* const kSec = "Shaders.TAA.FrameWarp";
		const bool enabled = TheSettingManager->GetSettingI(kSec, "Enabled") != 0;
		if (!enabled) {
			detail::sCalib.OnCutOrMenu();
			detail::sHasPrevCam = false;
			return;
		}
		const bool maskFirstPerson = TheSettingManager->GetSettingI(kSec, "MaskFirstPerson") != 0;
		const float maxAngleDeg = std::clamp(TheSettingManager->GetSettingF(kSec, "MaxAngleDeg"), 1.0f, 15.0f);
		const float debugForceYawDeg = std::clamp(TheSettingManager->GetSettingF(kSec, "DebugForceYawDeg"), -10.0f, 10.0f);

		detail::EnsureRawInputInit();
		ImGuiManager::EnsureMouseHook();
		detail::DrainRawInputOnOwnerThread();

		const int64_t consumedDX = detail::sConsumedDX.exchange(0, std::memory_order_relaxed);
		const int64_t consumedDY = detail::sConsumedDY.exchange(0, std::memory_order_relaxed);
		const int64_t lateDX = detail::sRawAccumX.load(std::memory_order_relaxed) - detail::sBaseRawX.load(std::memory_order_relaxed);
		const int64_t lateDY = detail::sRawAccumY.load(std::memory_order_relaxed) - detail::sBaseRawY.load(std::memory_order_relaxed);

		const auto& gs = TheShaderManager->GameState;
		auto* const ui = InterfaceManager;
		const bool inMenuOrCut =
			!Player || !Player->parentCell ||
			!ui || ui->currentMode != 1 || ui->IsActive(Menu::kMenuType_Loading) ||
			gs.PipBoyIsOn || gs.VATSIsOn || gs.OverlayIsOn || gs.isDialog || gs.isPersuasion || gs.FaceMenuIsOn || gs.isCameraCut ||
			ImGuiManager::IsVisible();

		// Extract current camera axes (InvViewMatrix rows: row0=Right, row1=Up, row2=Forward in Gamebryo Z-up world).
		const D3DXMATRIX& invV = TheRenderManager->InvViewMatrix;
		const float curRight[3] = { invV._11, invV._12, invV._13 };
		const float curUp[3]    = { invV._21, invV._22, invV._23 };
		const float curFwd[3]   = { invV._31, invV._32, invV._33 };

		if (detail::sHasPrevCam) {
			float actualDYaw = 0.0f, actualDPitch = 0.0f;
			FrameWarpMath::MeasureCameraTurn(detail::sPrevRight, detail::sPrevUp, detail::sPrevFwd, curFwd, actualDYaw, actualDPitch);
			detail::sCalib.Observe(consumedDX, consumedDY, actualDYaw, actualDPitch, !inMenuOrCut);
		}
		std::memcpy(detail::sPrevRight, curRight, sizeof(curRight));
		std::memcpy(detail::sPrevUp,    curUp,    sizeof(curUp));
		std::memcpy(detail::sPrevFwd,   curFwd,   sizeof(curFwd));
		detail::sHasPrevCam = true;

		if (inMenuOrCut) return;

		// Pre-warm standalone Latewarp helper during idle frames so first mouse movement has zero startup hitch.
		const bool dlssWanted = TheSettingManager->GetSettingI("Shaders.TAA.Status", "Enabled") != 0 &&
			TheSettingManager->GetSettingI("Shaders.TAA.DLSS", "Enabled") != 0;
		Upscaler::WarmupLatewarp(RenderTarget, dlssWanted);

		float dYaw = 0.0f, dPitch = 0.0f;
		constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
		if (std::fabs(debugForceYawDeg) >= 0.01f) {
			dYaw = debugForceYawDeg * kDegToRad;
			dPitch = 0.0f;
		} else {
			if (!detail::sCalib.PredictTurn(lateDX, lateDY, dYaw, dPitch)) {
				detail::sSkippedZeroFrames++;
				return;
			}
		}

		const D3DXMATRIX& P = TheRenderManager->projMatrix;
		float M[16] = {}, invM[16] = {};
		if (!FrameWarpMath::BuildWarpMatrices(
			P._11, P._22,
			curRight[2], curUp[2], curFwd[2],
			dYaw, dPitch, maxAngleDeg * kDegToRad,
			M, invM)) {
			return;
		}

		// Determine active viewmodel depth subrect size (handles RenderScale < 1 and FirstPersonNativeScale seamlessly).
		const bool isFp = TheCameraManager && TheCameraManager->IsFirstPerson();
		IDirect3DTexture9* vmDepth = (maskFirstPerson && isFp && TheTextureManager) ? TheTextureManager->DepthTextureViewModel : nullptr;
		UINT vmW = TheRenderManager->width;
		UINT vmH = TheRenderManager->height;
		if (vmDepth) {
			D3DSURFACE_DESC vmDesc = {};
			if (SUCCEEDED(vmDepth->GetLevelDesc(0, &vmDesc))) {
				vmW = vmDesc.Width;
				vmH = vmDesc.Height;
				// If RenderScale < 1 drew the viewmodel into the top-left RenderRect (and FirstPersonNativeScale did not draw native-res),
				// RenderRect::End() has already run by PostTonemap, so read LastScaleX/Y when LastRectFrame matches this frame.
				const bool usedRenderRect = TheFrameRateManager && RenderRect::LastRectFrame == TheFrameRateManager->FrameNumber &&
					RenderRect::LastScaleX < 0.999f && RenderRect::LastScaleY < 0.999f;
				if (usedRenderRect && !DeferredFirstPerson::NativeLayerActive &&
					vmW == TheRenderManager->width && vmH == TheRenderManager->height) {
					vmW = (UINT)std::floor((float)vmW * RenderRect::LastScaleX + 0.5f);
					vmH = (UINT)std::floor((float)vmH * RenderRect::LastScaleY + 0.5f);
				}
			}
		}

		if (Upscaler::EvaluateLatewarp(
			Device, RenderTarget, vmDepth, vmW, vmH,
			TheRenderManager->IsReversedDepth(), maskFirstPerson && isFp,
			M, invM)) {
			detail::sWarpedFrames++;
			const UInt64 fn = TheFrameRateManager ? TheFrameRateManager->FrameNumber : detail::sWarpedFrames;
			if (detail::sWarpedFrames == 1 || (fn - detail::sLastLogFrame >= 1800 && detail::sWarpedFrames > 1)) {
				detail::sLastLogFrame = fn;
				Logger::Log("UNOFFICIAL FrameWarp: %llu warped / %llu idle frames (calib=%.5f/%.5f rad/cnt, last turn=%.2f/%.2f deg, mask=%s)",
					(unsigned long long)detail::sWarpedFrames, (unsigned long long)detail::sSkippedZeroFrames,
					detail::sCalib.radPerCountX, detail::sCalib.radPerCountY,
					dYaw / kDegToRad, dPitch / kDegToRad, (vmDepth != nullptr) ? "1st-person" : "off");
			}
		}
	}

} // namespace FrameWarp
