// First-person camera layered over the stock SADX camera system.
// The game camera still runs every frame (so its internal state, events and
// act transitions keep working); we just overwrite the resulting camera
// position/angle with an eye-level view before it is used for rendering.
#include "common.h"

ViewState g_view;

static FunctionHook<void, task*> Camera_t(Camera);
static FunctionHook<void, task*> CameraDisplay_t(CameraDisplay);
static FunctionHook<void, task*> E102Display_t(E102Display);

static task* g_lastPlayer = nullptr;
static Angle g_gameFov = 0;

// Mouse deltas accumulated by the window hook in mod.cpp.
extern long g_mouseDX, g_mouseDY;
short g_rightX = 0, g_rightY = 0; // right stick, captured in OnInput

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
	if (IsEventCamera())
		return false;
	// 15 = normal gameplay, 16 = paused (keep the view while paused).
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

	Angle fov = g_gameFov;
	if (g_cfg.fov > 0)
		fov = RadToAng(g_cfg.fov * kPi / 180.0f);
	if (g_view.zoomFov > 0 && fov)
		fov = (Angle)((float)fov * g_view.zoomFov / 90.0f);
	if (fov && (g_cfg.fov > 0 || g_view.zoomFov > 0))
		njSetPerspective(fov);
}

static void __cdecl Camera_r(task* tp)
{
	Camera_t.Original(tp);
	ApplyToCamera();
}

static void __cdecl CameraDisplay_r(task* tp)
{
	ApplyToCamera();
	CameraDisplay_t.Original(tp);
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
			g_gameFov = GetHorizontalFOV_BAMS();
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
	float sx = g_rightX / 128.0f, sy = g_rightY / 128.0f;
	if (fabsf(sx) < 0.15f) sx = 0;
	if (fabsf(sy) < 0.15f) sy = 0;
	dyaw -= sx * 210.0f / 60.0f * g_cfg.stickSens * zoomScale;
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
