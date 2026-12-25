// First-person camera (Gamma and Sonic) layered over the stock SADX camera system.
//
// The stock camera task still runs every frame (events, act changes and camera
// layouts keep working), but it runs on its *own* saved state so it never gets
// dragged into Gamma's head. After it finishes we put our eye position/angles
// into camera_twp, where the rest of the frame (player input direction, sound,
// culling) reads them, and rebuild the view ourselves with the game's
// view-setup routine (0x435600). The stock camera calls that routine inside its
// exec, so overwriting camera_twp afterwards is not enough by itself.
#include "common.h"
#include "d3d8.h"

ViewState g_view;

static FunctionHook<void, task*> Camera_t(Camera);
static FunctionHook<void, task*> E102Display_t(E102Display);
static FunctionHook<void, task*> SonicDisplay_t(SonicDisplay);
static FunctionHook<void, NJS_OBJECT*, LATE> LateDrawObject_t(late_DrawObject);
static bool g_dropLateDraws = false;

// Drops models queued for the late (transparent) pass while the player draws invisibly.
static void __cdecl LateDrawObject_r(NJS_OBJECT* obj, LATE flags)
{
	if (!g_dropLateDraws)
		LateDrawObject_t.Original(obj, flags);
}

// A player's display routine isn't only drawing: it also writes gameplay state
// the rest of the frame depends on. Gamma's updates p.height (playerwk+0x110)
// from his head bone each frame, and his "person" collision shape uses that, so
// with the routine skipped rings, springs and other objects stopped noticing
// him. Sonic's is treated the same way. So run it every frame, but with colour
// and depth writes switched off at the device. The game never changes ZENABLE
// or COLORWRITEENABLE itself, so its render-state caches are unaffected.
static void DrawInvisible(FunctionHook<void, task*>& display, task* tp)
{
	void* d = Direct3D_Device;
	if (!d)
	{
		display.Original(tp);
		return;
	}
	DWORD colorWrite = 0xF, zEnable = TRUE;
	VCall<HRESULT>(d, dev::GetRenderState, D3DRS_COLORWRITEENABLE, &colorWrite);
	VCall<HRESULT>(d, dev::GetRenderState, D3DRS_ZENABLE, &zEnable);
	VCall<HRESULT>(d, dev::SetRenderState, D3DRS_COLORWRITEENABLE, (DWORD)0);
	VCall<HRESULT>(d, dev::SetRenderState, D3DRS_ZENABLE, (DWORD)FALSE);
	g_dropLateDraws = true;
	display.Original(tp);
	g_dropLateDraws = false;
	VCall<HRESULT>(d, dev::SetRenderState, D3DRS_COLORWRITEENABLE, colorWrite);
	VCall<HRESULT>(d, dev::SetRenderState, D3DRS_ZENABLE, zEnable);
}

static task* g_lastPlayer = nullptr;

// Stock camera state, preserved across frames while we own the view.
static taskwk* g_stockTwp = nullptr;
static NJS_VECTOR g_stockPos{};
static Angle3 g_stockAng{};

short g_rightX = 0, g_rightY = 0; // right stick, captured in OnInput
extern long g_mouseDX, g_mouseDY; // cursor deltas gathered in mod.cpp

// usercall void SetCameraView(taskwk* twp@<eax>): builds the view matrix and
// sets View (0x3AAD0A0) from twp->ang (Y, then X, then -Z) and twp->pos.
static const void* const kSetCameraView = (void*)0x435600;
static void SetCameraView(taskwk* twp)
{
	__asm
	{
		mov eax, twp
		call kSetCameraView
	}
}

NJS_VECTOR DirFromAngles(float yaw, float pitch)
{
	float cp = cosf(pitch);
	return { -sinf(yaw) * cp, sinf(pitch), -cosf(yaw) * cp };
}

void AddViewPunch(float degrees)
{
	g_view.punchPitch += degrees * (kPi / 180.0f);
}

// Event cameras are cutscenes, except the ones used while the stage is still being
// played: those would take away view, HUD, weapons and input mid-game.
// - Bosses: E-103 sets 0x34 (CAMMD_CHAOS_STINIT) and then 0x38 (CAMMD_E103).
// - PathCamera1: scenic camera while the player is inside the box around a camera path
//   (0x4BBD7C), e.g. near the start of Red Mountain. Set by function, so its mode is 0xFF.
static bool CutsceneCamera()
{
	if (Camera_Mode != 0) // scripted camera action
		return true;
	if (!IsEventCamera())
		return false;
	const uint8_t mode = *(const uint8_t*)0x3B2CADE; // current camera mode (CAMMD_*)
	if (mode == 0xFF)
		return *(void* const*)0x3B2CAE4 != (void*)PathCamera1; // current camera function
	return mode != 0x34 && mode != 0x38;
}

bool FirstPersonActive()
{
	if (!playertwp[0] || !playertp[0] || !camera_twp)
		return false;
	if (!FirstPersonCharacter(CurrentCharacter))
		return false;
	if (CutsceneCamera())
		return false;
	// 15 = normal gameplay, 16 = paused (keep the view while paused), 4 = level start.
	return GameState == 15 || GameState == 16 || GameState == 4;
}

static void UpdateBasis()
{
	float pitch = g_view.pitch + g_view.punchPitch;
	g_view.fwd = DirFromAngles(g_view.yaw, pitch);
	g_view.right = Norm(Cross(g_view.fwd, V3(0, 1, 0)));
	g_view.up = Cross(g_view.right, g_view.fwd);
	taskwk* ptwp = playertwp[0];
	float eye = CurrentCharacter == Characters_Sonic ? g_cfg.eyeHeightSonic : g_cfg.eyeHeight;
	g_view.eye = ptwp->pos + V3(0, eye, 0);
}

static void ApplyToCamera()
{
	if (!FirstPersonActive())
		return;
	UpdateBasis();
	camera_twp->pos = g_view.eye;
	camera_twp->ang.x = RadToAng(g_view.pitch + g_view.punchPitch);
	camera_twp->ang.y = RadToAng(g_view.yaw);
	camera_twp->ang.z = 0;

	if (g_cfg.fov > 0)
	{
		float fov = g_cfg.fov;
		if (g_view.zoomFov > 0)
			fov = g_view.zoomFov;
		njSetPerspective(RadToAng(fov * kPi / 180.0f));
	}
	SetCameraView(camera_twp);
}

static void __cdecl Camera_r(task* tp)
{
	bool fp = FirstPersonActive();
	if (camera_twp != g_stockTwp)
		g_stockTwp = nullptr; // new camera task (level load): nothing to restore
	if (fp && g_stockTwp)
	{
		// Give the stock camera back its own state so its smoothing doesn't drift.
		camera_twp->pos = g_stockPos;
		camera_twp->ang = g_stockAng;
	}
	Camera_t.Original(tp);
	if (camera_twp)
	{
		g_stockTwp = camera_twp;
		g_stockPos = camera_twp->pos;
		g_stockAng = camera_twp->ang;
	}
	if (!g_dbg.stockCamera)
		ApplyToCamera();
}

// The player's body would block the view: run its display invisibly, then draw
// our weapon/effects.
static void PlayerDisplay(FunctionHook<void, task*>& display, task* tp)
{
	if (FirstPersonActive() && tp == playertp[0])
	{
		if (g_dbg.drawGamma)
			display.Original(tp); // F5 debug: show the body
		else
			DrawInvisible(display, tp);
		// While paused only display code runs; leave our effects out so the
		// pause menu draws normally (it was invisible in v0.1).
		if (GameState != 16)
			Weapons_Draw();
		return;
	}
	display.Original(tp);
}

static void __cdecl E102Display_r(task* tp) { PlayerDisplay(E102Display_t, tp); }
static void __cdecl SonicDisplay_r(task* tp) { PlayerDisplay(SonicDisplay_t, tp); }

bool FirstPersonCharacter(int character)
{
	switch (character)
	{
	case Characters_Gamma: return g_cfg.fpGamma;
	case Characters_Sonic: return g_cfg.fpSonic;
	default: return false;
	}
}

void Camera_Init()
{
	Camera_t.Hook(Camera_r);
	E102Display_t.Hook(E102Display_r);
	SonicDisplay_t.Hook(SonicDisplay_r);
	LateDrawObject_t.Hook(LateDrawObject_r);
}

void Camera_Frame()
{
	// New player object (level start / restart): face the same way Gamma spawned.
	if (playertp[0] != g_lastPlayer)
	{
		g_lastPlayer = playertp[0];
		if (playertwp[0])
		{
			g_view.yaw = AngToRad(playertwp[0]->ang.y - 0x4000);
			g_view.pitch = 0;
			g_view.punchPitch = 0;
			Weapons_Reset();
			World_Reset();
		}
	}
	if (!FirstPersonActive() || GameState == 16)
	{
		g_mouseDX = g_mouseDY = 0;
		return;
	}

	// HL1 mouse: degrees = counts * sensitivity * m_yaw (0.022)
	float zoomScale = g_view.zoomFov > 0 ? g_view.zoomFov / 90.0f : 1.0f;
	float degPerCount = 0.022f * g_cfg.hlSens * g_cfg.mouseSens * zoomScale;
	float dyaw = -(float)g_mouseDX * degPerCount;
	float dpitch = -(float)g_mouseDY * degPerCount * (g_cfg.invertY ? -1.0f : 1.0f);
	g_mouseDX = g_mouseDY = 0;

	// Right stick (cl_yawspeed / cl_pitchspeed style, deg/sec)
	// Right stick: proportional with a rescaled deadzone and a power curve, so small
	// deflections give fine aim and full deflection turns at cl_yawspeed-like rates.
	// The pad range depends on the input mod (+-128 or +-32768), so normalise either.
	auto Axis = [](short raw) {
		float v = (float)raw / ((raw > 256 || raw < -256) ? 32768.0f : 128.0f);
		float a = fminf(fabsf(v), 1.0f);
		const float dz = 0.12f;
		if (a < dz) return 0.0f;
		a = (a - dz) / (1.0f - dz);
		return copysignf(a * a, v);
	};
	float sx = Axis(g_rightX), sy = Axis(g_rightY);
	dyaw -= sx * 210.0f / 60.0f * g_cfg.stickSens * zoomScale;
	// Stick down is positive on SADX pads, so pushing up (negative) looks up.
	dpitch -= sy * 150.0f / 60.0f * g_cfg.stickSens * zoomScale * (g_cfg.invertY ? -1.0f : 1.0f);

	g_view.yaw += dyaw * (kPi / 180.0f);
	g_view.pitch += dpitch * (kPi / 180.0f);
	const float lim = 89.0f * kPi / 180.0f;
	if (g_view.pitch > lim) g_view.pitch = lim;
	if (g_view.pitch < -lim) g_view.pitch = -lim;
	if (g_view.yaw > kPi) g_view.yaw -= 2 * kPi;
	if (g_view.yaw < -kPi) g_view.yaw += 2 * kPi;

	// HL1 punchangle decays at 10 deg/s style rate.
	float decay = (10.0f + fabsf(g_view.punchPitch) * 180.0f / kPi * 0.5f) * (kPi / 180.0f) / 60.0f;
	if (fabsf(g_view.punchPitch) <= decay) g_view.punchPitch = 0;
	else g_view.punchPitch -= copysignf(decay, g_view.punchPitch);

	UpdateBasis();
}
