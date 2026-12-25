#pragma once
// Shared declarations for the Freeman for SADX mod.
// Gamma keeps Sonic Adventure's own movement physics; this mod swaps the
// camera to first person and replaces his arm cannon with an HL1-style arsenal.

#include <SADXModLoader.h>
#include <FunctionHook.h>
#include <math.h>
#include <stdint.h>
#include <string>

// ---------------------------------------------------------------- config
struct ModConfig
{
	int level = LevelIDs_FinalEgg;
	int act = -1;                 // -1 = Gamma's act for that level
	bool debugKeys = false;       // dev: F5-F8 toggles + collision readout
	bool bootToLevel = false;     // dev shortcut: skip menus and load straight into `level`
	float eyeHeight = 14.0f;      // camera height above Gamma's origin
	float eyeHeightSonic = 14.0f; // same for Sonic
	bool fpGamma = true;          // first person when playing these characters
	bool fpSonic = false; // experimental, opt-in
	int bootCharacter = Characters_Gamma;
	float mouseSens = 1.0f;       // multiplier on 0.022 deg/count (HL1 m_yaw)
	float hlSens = 3.0f;          // HL1 "sensitivity" cvar
	float stickSens = 1.0f;
	bool invertY = false;
	bool wasd = true;             // WASD moves, Space jumps (first person)
	bool fastSwitch = false;      // HL hud_fastswitch: wheel/number keys switch at once instead of highlighting
	float fov = 90.0f;            // HL1 default horizontal FOV
	bool sounds = true;
	float soundVolume = 0.35f;    // 0..1 master volume for HL sounds
	bool hevVoice = true;         // Gamma's action voice clips become HEV suit lines (fvox)
	std::string hlPath;           // path to the user's Half-Life install (valve/sound, valve/models)
	bool viewmodels = true;       // draw HL's v_*.mdl first-person models (falls back to boxes if missing)
	float viewmodelFov = 90.0f;   // HL-style FOV for the viewmodel (horizontal at 4:3)
	bool hlHud = true;            // HL sprite HUD (replaces SADX's ring/time/lives display)
};
extern ModConfig g_cfg;

// Developer > DebugKeys: F5-F8 switch parts of the mod off at runtime to bisect bugs.
struct DebugToggles
{
	bool drawGamma = false;   // F5: draw the player's body (Gamma or Sonic) normally
	bool stockCamera = false; // F6: don't override the camera
	bool noWeapons = false;   // F7: skip all weapon logic (no traces, no target scans)
	bool sadxHud = false;     // F8: SADX's HUD instead of HL's
};
extern DebugToggles g_dbg;
extern int g_traceCalls;      // TraceWorld calls this frame (debug readout)
extern const HelperFunctions* g_helper;
extern std::string g_modPath;

// ---------------------------------------------------------------- math
constexpr float kPi = 3.14159265358979f;
// One HL1 unit expressed in SA units. HL1 player = 72u tall, Gamma ~ 16u.
constexpr float kHL = 0.22f;

inline float AngToRad(int a) { return (float)a * (2.0f * kPi / 65536.0f); }
inline int RadToAng(float r) { return (int)(r * (65536.0f / (2.0f * kPi))); }

inline NJS_VECTOR V3(float x, float y, float z) { return { x, y, z }; }
inline NJS_VECTOR operator+(const NJS_VECTOR& a, const NJS_VECTOR& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline NJS_VECTOR operator-(const NJS_VECTOR& a, const NJS_VECTOR& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline NJS_VECTOR operator*(const NJS_VECTOR& a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(const NJS_VECTOR& a, const NJS_VECTOR& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline NJS_VECTOR Cross(const NJS_VECTOR& a, const NJS_VECTOR& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float Len(const NJS_VECTOR& a) { return sqrtf(Dot(a, a)); }
inline NJS_VECTOR Norm(const NJS_VECTOR& a) { float l = Len(a); return l > 1e-6f ? a * (1.0f / l) : V3(0, 0, 0); }
float Frand(float lo, float hi);

// ---------------------------------------------------------------- view (camera.cpp)
struct ViewState
{
	float yaw = 0;    // radians, SA convention: forward = (-sin yaw, 0, -cos yaw)
	float pitch = 0;  // radians, positive = look up
	NJS_VECTOR eye{};
	NJS_VECTOR fwd{ 0, 0, -1 }, right{ 1, 0, 0 }, up{ 0, 1, 0 };
	float punchPitch = 0; // weapon recoil kick (radians), decays
	float zoomFov = 0;    // 0 = no zoom, else FOV degrees
};
extern ViewState g_view;
void Camera_Init();
void Camera_Frame();                 // mouse/stick look, called from OnFrame
bool FirstPersonActive();            // true while we own the camera
bool FirstPersonCharacter(int character); // supported and enabled in config
NJS_VECTOR DirFromAngles(float yaw, float pitch);
void AddViewPunch(float degrees);

// ---------------------------------------------------------------- input (mod.cpp)
struct InputState
{
	bool fire, alt, reload, use;
	bool firePressed, altPressed, reloadPressed;
	int  selectSlot;       // 1..5, 0 = none this frame
	int  cycle;            // +1 next, -1 prev, 0 none
	bool lastWeapon;
};
extern InputState g_in;
extern short g_rightX, g_rightY; // right stick, captured in OnInput before we clear it

// ---------------------------------------------------------------- weapons (weapons.cpp)
void Weapons_Init();
void Weapons_Reset();                // on level (re)start
void Weapons_Frame();                // logic, called from OnFrame
void Weapons_Draw();                 // world-space effects + viewmodel, called from a display task
void Weapons_DrawHud();
void Weapons_OnRingPickup(int delta);

// What the HUD needs to know about the arsenal (filled by weapons.cpp).
struct HudWeapon
{
	const char* sprites;   // HL sprite list, e.g. "weapon_9mmar" (sprites/weapon_9mmar.txt)
	int slot, pos;         // 0-based bucket and position
	int clip;              // -1 = no clip
	int ammo1, max1;       // -1 = no primary ammo (crowbar)
	int ammo2, max2;       // -1 = no secondary ammo
	bool hasAmmo;
};
struct HudInfo
{
	int count, cur;
	int sel;               // highlighted in the weapon menu (wheel choice not yet taken), else cur
	HudWeapon w[16];
	bool listOpen;         // weapon selection menu visible
	bool zoomed;
};
void Weapons_GetHudInfo(HudInfo& out);

// ---------------------------------------------------------------- HL HUD (hud.cpp)
void Hud_Init();
bool Hud_Ready();      // HL HUD sprites found in the user's install
void Hud_Draw();       // called at the end of the frame's scene

// ---------------------------------------------------------------- world (world.cpp)
struct TraceResult
{
	bool hit;            // hit world geometry
	NJS_VECTOR end;      // stop point
	NJS_VECTOR normal;   // approximate surface normal (if hit)
	float frac;
};
TraceResult TraceWorld(const NJS_VECTOR& start, const NJS_VECTOR& end, float radius = 0.5f);

// Enemy-ish tasks we can shoot. Built each frame from the CCL collision registrations.
struct Target
{
	task* tp;
	NJS_VECTOR center;
	float radius;
	bool lockable;       // false: stops shots, but homing weapons ignore it (invincible body)
};
int  CollectTargets(Target* out, int max);
// Ray vs targets, returns index of nearest target hit before maxDist (or -1).
int  RayTargets(const Target* t, int n, const NJS_VECTOR& o, const NJS_VECTOR& d, float maxDist, float* outDist);
// Apply HL-style damage. Enemies get a hidden HP pool; when it runs out we
// spawn a one-frame "bullet" collision on them so the game kills them its own way.
void DamageTarget(task* tp, const NJS_VECTOR& at, float damage);
void RadiusDamage(const NJS_VECTOR& at, float radiusHL, float damage, bool hurtPlayer);
void World_Frame();
void World_Reset();
void World_DebugDraw(int row, uint32_t argb); // DebugKeys readout: what the crosshair is on
void HurtPlayer(float damage);

// ---------------------------------------------------------------- audio (audio.cpp)
void Audio_Init();
void Audio_HookVoices(); // swap Gamma's voice clips for HEV lines (HalfLife > HevVoice)
void Audio_Play(const char* hlSoundPath, float volume = 1.0f, float pitch = 1.0f); // e.g. "weapons/pl_gun3.wav"
int  Audio_PlayLoop(const char* hlSoundPath, float volume = 1.0f);                 // returns handle
void Audio_Stop(int handle);
void Audio_SetVolume(int handle, float volume);                                    // e.g. fade a loop with distance

// ---------------------------------------------------------------- HL viewmodels (studio.cpp)
// Loads <hlPath>/valve/models/<mdl>.mdl on first use. Returns false if the model is unavailable.
bool Viewmodel_Set(const char* mdl);
bool Viewmodel_Play(const char* seq);    // by sequence name; random pick among duplicates
void Viewmodel_SetIdles(const char* list); // space-separated; first = main idle, rest = fidgets
void Viewmodel_Idle();                   // go straight to the main idle
bool Viewmodel_Playing(const char* seq);
bool Viewmodel_Busy();                   // a non-idle sequence is still running
void Viewmodel_Frame(float dt);
// Draws in view space (call from a display function). Bob is in HL units.
bool Viewmodel_Draw(float bobForward, float bobUp, int muzzleFrames, uint32_t muzzleColor);

// ---------------------------------------------------------------- world-space draws (studio.cpp)
// Queued from a display function and drawn together by Fx_Flush, straight through D3D
// with the game's camera and depth buffer. Widths and radii are in SA units.
void Fx_Tri(const NJS_VECTOR& a, const NJS_VECTOR& b, const NJS_VECTOR& c, uint32_t argb, bool additive = false);
// Thick camera-facing line; soft = colour fades out toward both edges (glow).
void Fx_Line(const NJS_VECTOR& a, const NJS_VECTOR& b, float width, uint32_t argb, bool additive = false, bool soft = false);
void Fx_Sprite(const NJS_VECTOR& at, float radius, uint32_t argb, bool additive = true); // soft round glow
void Fx_Sphere(const NJS_VECTOR& at, float radius, uint32_t argb);
// HL world model (<hlPath>/valve/models/<mdl>.mdl), x along fwd, z along up. False if unavailable.
bool Fx_Model(const char* mdl, const NJS_VECTOR& pos, const NJS_VECTOR& fwd, const NJS_VECTOR& up, float scale);
void Fx_Capture(); // record the camera: call from the display function that queued the draws
void Fx_Flush();   // draw everything queued (at scene end, so later world draws can't cover it)

// ---------------------------------------------------------------- draw helpers (draw.cpp)
void Draw_Line(const NJS_VECTOR& a, const NJS_VECTOR& b, uint32_t argb);
void Draw_Tri(const NJS_VECTOR& a, const NJS_VECTOR& b, const NJS_VECTOR& c, uint32_t argb);
void Draw_Box(const NJS_VECTOR& center, const NJS_VECTOR& ax, const NJS_VECTOR& ay, const NJS_VECTOR& az, uint32_t argb);
void Draw_Explosion(const NJS_VECTOR& at, float scale);
void Draw_Text(int col, int row, uint32_t argb, const char* fmt, ...);
