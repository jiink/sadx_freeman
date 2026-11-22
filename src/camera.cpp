// First-person camera layered over the stock SADX camera system.
//
// The stock camera task still runs every frame (events, act changes and camera
// layouts keep working), but it runs on its *own* saved state so it never gets
// dragged into Gamma's head. After it finishes we put our eye position/angles
// into camera_twp, where the rest of the frame (player input direction, sound,
// culling) reads them, and rebuild the view ourselves with the game's
// view-setup routine (0x435600). The stock camera calls that routine inside its
// exec, so overwriting camera_twp afterwards is not enough by itself.
#include "common.h"

ViewState g_view;

static FunctionHook<void, task*> Camera_t(Camera);
static FunctionHook<void, task*> CameraDisplay_t(CameraDisplay);
static FunctionHook<void, task*> E102Display_t(E102Display);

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

bool FirstPersonActive()
{
	if (!playertwp[0] || !playertp[0] || !camera_twp)
		return false;
	if (CurrentCharacter != Characters_Gamma)
		return false;
	if (IsEventCamera() || Camera_Mode != 0) // event camera or scripted camera action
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
	g_view.eye = ptwp->pos + V3(0, g_cfg.eyeHeight, 0);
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
	ApplyToCamera();
}

static void __cdecl CameraDisplay_r(task* tp)
{
	CameraDisplay_t.Original(tp);
	// Re-assert our view in case anything between exec and display touched it.
	ApplyToCamera();
}

// Gamma's body would block the view; draw our weapon/effects instead.
static void __cdecl E102Display_r(task* tp)
{
	if (FirstPersonActive() && tp == playertp[0])
	{
		Weapons_Draw();
		return;
	}
	E102Display_t.Original(tp);
}

void Camera_Init()
{
	Camera_t.Hook(Camera_r);
	CameraDisplay_t.Hook(CameraDisplay_r);
	E102Display_t.Hook(E102Display_r);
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
