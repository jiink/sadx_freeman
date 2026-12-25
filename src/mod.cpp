// Entry points for the SADX Mod Loader.
#include "common.h"

ModConfig g_cfg;
DebugToggles g_dbg;
const HelperFunctions* g_helper = nullptr;
std::string g_modPath;
InputState g_in{};
long g_mouseDX = 0, g_mouseDY = 0;
static long g_wheel = 0;
static WNDPROC g_origWndProc = nullptr;
static HWND g_hookedWnd = nullptr;
static bool g_captured = false;

// ------------------------------------------------------------------ config
static std::string Trim(std::string s)
{
	while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n' || s.back() == '\t')) s.pop_back();
	size_t i = 0;
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
	return s.substr(i);
}

// config.ini sections match the groups in configschema.xml (the SA Mod Manager's
// "Configure Mod" dialog writes them). Older configs kept everything under
// [Freeman], so that section is still read as a fallback.
static void LoadConfig()
{
	std::string path = g_modPath + "\\config.ini";
	char buf[512];
	auto S = [&](const char* section, const char* key, const char* def) {
		GetPrivateProfileStringA(section, key, "", buf, sizeof(buf), path.c_str());
		if (!Trim(buf).empty())
			return Trim(buf);
		GetPrivateProfileStringA("Freeman", key, def, buf, sizeof(buf), path.c_str());
		return Trim(buf);
	};
	auto F = [&](const char* section, const char* key, float def) {
		std::string v = S(section, key, "");
		return v.empty() ? def : (float)atof(v.c_str());
	};
	// The mod manager writes True/False; hand-edited configs may use 1/0.
	auto B = [&](const char* section, const char* key, bool def) {
		std::string v = S(section, key, "");
		if (v.empty()) return def;
		return !_stricmp(v.c_str(), "true") || atof(v.c_str()) != 0;
	};
	g_cfg.debugKeys = B("Developer", "DebugKeys", false);
	g_cfg.bootToLevel = B("Developer", "BootToLevel", false);
	g_cfg.bootCharacter = (int)F("Developer", "Character", Characters_Gamma);
	if (g_cfg.bootCharacter != Characters_Sonic) g_cfg.bootCharacter = Characters_Gamma;
	g_cfg.fpGamma = B("Characters", "FirstPersonGamma", true);
	g_cfg.fpSonic = B("Characters", "FirstPersonSonic", false);
	g_cfg.eyeHeightSonic = F("Characters", "SonicEyeHeight", 14.0f);
	g_cfg.level = (int)F("Developer", "Level", LevelIDs_FinalEgg);
	g_cfg.act = (int)F("Developer", "Act", -1);
	g_cfg.hlSens = F("Controls", "Sensitivity", 3.0f);
	g_cfg.mouseSens = F("Controls", "MouseScale", 1.0f);
	g_cfg.stickSens = F("Controls", "StickScale", 1.0f);
	g_cfg.invertY = B("Controls", "InvertY", false);
	g_cfg.wasd = B("Controls", "KeyboardMovement", true);
	g_cfg.fastSwitch = B("Controls", "FastWeaponSwitch", false);
	g_cfg.fov = F("View", "FOV", 90);
	g_cfg.eyeHeight = F("View", "EyeHeight", 14.0f);
	g_cfg.viewmodels = B("View", "Viewmodels", true);
	g_cfg.viewmodelFov = F("View", "ViewmodelFOV", 90);
	g_cfg.hlHud = B("View", "HalfLifeHud", true);
	g_cfg.sounds = B("HalfLife", "Sounds", true);
	g_cfg.hevVoice = B("HalfLife", "HevVoice", true);
	g_cfg.soundVolume = fminf(fmaxf(F("HalfLife", "SoundVolume", 35) / 100.0f, 0.0f), 1.0f);
	g_cfg.hlPath = S("HalfLife", "HalfLifePath", "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Half-Life");
}

// ------------------------------------------------------------------ boot straight into a stage as Gamma
static void SetupBoot()
{
	if (!g_cfg.bootToLevel)
		return;
	// Same patches the mod loader's TestSpawn (-l/-a/-c) applies.
	int act = g_cfg.act;
	if (act < 0 && g_cfg.bootCharacter == Characters_Sonic)
		act = 0; // Sonic starts every one of his stages in its first act
	else if (act < 0)
	{
		// Auto: the act Gamma actually plays in each of his stages.
		switch (g_cfg.level)
		{
		case LevelIDs_EmeraldCoast: act = 2; break;
		case LevelIDs_WindyValley: act = 0; break;
		case LevelIDs_RedMountain: act = 1; break;
		case LevelIDs_HotShelter: act = 2; break;
		case LevelIDs_FinalEgg: act = 2; break;
		default: act = 0; break;
		}
	}
	CurrentLevel = (Sint16)g_cfg.level;
	CurrentAct = (Sint8)act;
	CurrentCharacter = (Sint8)g_cfg.bootCharacter;
	WriteData<5>(reinterpret_cast<void*>(0x00415007), static_cast<uint8_t>(0x90u)); // keep CurrentCharacter
	WriteJump(LoadPlayerMotionData, (void*)0x5034A0);
	WriteData(reinterpret_cast<GameModes*>(0x0040C10C), GameModes_Trial);         // skip menus
}

// ------------------------------------------------------------------ mouse
// Mouse look reads the cursor offset from the window centre each frame and then
// re-centres it. (An earlier version used raw input, but other input mods
// re-register the process-wide raw mouse device, and clipping the cursor to a
// 1px rect stopped it from moving at all.) The window subclass is only kept for
// the scroll wheel.
static LRESULT CALLBACK WndProc_r(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_MOUSEWHEEL)
		g_wheel += GET_WHEEL_DELTA_WPARAM(wp);
	return CallWindowProcA(g_origWndProc, h, msg, wp, lp);
}

static void EnsureMouseHook()
{
	HWND h = WindowHandle;
	if (!h || h == g_hookedWnd)
		return;
	g_hookedWnd = h;
	g_origWndProc = (WNDPROC)SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)WndProc_r);
}

static bool GameFocused()
{
	HWND fg = GetForegroundWindow();
	DWORD pid = 0;
	GetWindowThreadProcessId(fg, &pid);
	return pid == GetCurrentProcessId();
}

static void UpdateCapture()
{
	bool want = g_hookedWnd && GameFocused() && FirstPersonActive() && GameState != 16;
	if (!want)
	{
		if (g_captured)
		{
			ClipCursor(nullptr);
			while (ShowCursor(TRUE) < 0) {}
			g_captured = false;
		}
		return;
	}
	RECT r;
	GetClientRect(g_hookedWnd, &r);
	POINT a{ r.left, r.top }, b{ r.right, r.bottom };
	ClientToScreen(g_hookedWnd, &a);
	ClientToScreen(g_hookedWnd, &b);
	POINT c{ (a.x + b.x) / 2, (a.y + b.y) / 2 };
	if (g_captured)
	{
		POINT p;
		if (GetCursorPos(&p))
		{
			g_mouseDX += p.x - c.x;
			g_mouseDY += p.y - c.y;
		}
	}
	else
	{
		while (ShowCursor(FALSE) >= 0) {}
		g_captured = true;
	}
	RECT clip{ a.x, a.y, b.x, b.y };
	ClipCursor(&clip);
	SetCursorPos(c.x, c.y);
}

static bool Key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

// ------------------------------------------------------------------ keyboard movement
// The mod loader turns keys into pad input itself (extlib/SDL2/SDLconfig.ini,
// [Keyboard]), which is why the game's own key settings don't apply under it.
// Its defaults put W on the right trigger, S on Y, A on X and Q on the left
// trigger, so in first person those keys fired, switched weapons, etc.
// Here we read the loader's bindings so we can cancel whatever it mapped our
// keys to, then drive the left stick from WASD and jump (A) from Space.
struct LoaderBind { const char* name; int def; unsigned buttons; int stick; }; // stick: 1 = left, 2 = right
static const LoaderBind kLoaderBinds[] = {
	{ "a", 88, Buttons_A, 0 }, { "b", 90, Buttons_B, 0 }, { "x", 65, Buttons_X, 0 }, { "y", 83, Buttons_Y, 0 },
	{ "start", 13, Buttons_Start, 0 }, { "back", 86, Buttons_D, 0 },
	{ "lefttrigger", 81, Buttons_L, 0 }, { "righttrigger", 87, Buttons_R, 0 },
	{ "leftshoulder", 67, Buttons_C, 0 }, { "rightshoulder", 66, Buttons_Z, 0 },
	{ "dpup", 104, Buttons_Up, 0 }, { "dpdown", 98, Buttons_Down, 0 }, { "dpleft", 100, Buttons_Left, 0 }, { "dpright", 102, Buttons_Right, 0 },
	{ "-lefty", 38, 0, 1 }, { "+lefty", 40, 0, 1 }, { "-leftx", 37, 0, 1 }, { "+leftx", 39, 0, 1 },
	{ "-righty", 73, 0, 2 }, { "+righty", 77, 0, 2 }, { "-rightx", 74, 0, 2 }, { "+rightx", 76, 0, 2 },
};
static const int kOurKeys[] = { 'W', 'A', 'S', 'D', VK_SPACE, 'Q', 'R', '1', '2', '3', '4', '5', VK_LCONTROL, VK_RCONTROL };
struct KeyEffect { unsigned buttons = 0; bool leftStick = false, rightStick = false; };
static KeyEffect g_keyEffect[sizeof(kOurKeys) / sizeof(kOurKeys[0])];

static void LoadLoaderBindings()
{
	char exe[MAX_PATH];
	GetModuleFileNameA(nullptr, exe, MAX_PATH);
	std::string dir = exe;
	dir = dir.substr(0, dir.find_last_of("\\/") + 1);
	std::string ini = dir + "mods\\.modloader\\extlib\\SDL2\\SDLconfig.ini";
	if (GetFileAttributesA(ini.c_str()) == INVALID_FILE_ATTRIBUTES)
		ini = dir + "SDLconfig.ini"; // loader falls back to the game folder
	for (auto& b : kLoaderBinds)
	{
		// Same lookup the loader does: first matching binding in [Keyboard] wins.
		int vk = GetPrivateProfileIntA("Keyboard", b.name, b.def, ini.c_str());
		for (size_t k = 0; k < sizeof(kOurKeys) / sizeof(kOurKeys[0]); k++)
		{
			if (vk != kOurKeys[k]) continue;
			KeyEffect& e = g_keyEffect[k];
			if (e.buttons || e.leftStick || e.rightStick) continue;
			e.buttons = b.buttons;
			e.leftStick = b.stick == 1;
			e.rightStick = b.stick == 2;
		}
	}
}

// Call before reading the pad: removes what the loader made of our keys.
// The loader updates its pad from WM_KEYUP messages, which can land a frame or
// more after GetAsyncKeyState already reports the key as up. So after a release
// keep cancelling until the loader has dropped the binding too (capped, in case
// a controller is holding the same button).
static void CancelLoaderKeys(PDS_PERIPHERAL& pad, bool focus)
{
	static int linger[sizeof(kOurKeys) / sizeof(kOurKeys[0])] = {};
	for (size_t k = 0; k < sizeof(kOurKeys) / sizeof(kOurKeys[0]); k++)
	{
		const KeyEffect& e = g_keyEffect[k];
		bool down = focus && Key(kOurKeys[k]);
		if (down)
			linger[k] = 15; // frames to keep cancelling after release
		else if (linger[k] > 0)
		{
			bool stillSet = (pad.on & e.buttons) != 0 || ((e.buttons & Buttons_L) && pad.l) || ((e.buttons & Buttons_R) && pad.r);
			if (!stillSet && !e.leftStick && !e.rightStick)
				linger[k] = 0;
			else
				linger[k]--;
		}
		if (!down && linger[k] <= 0)
			continue;
		pad.on &= ~e.buttons;
		pad.press &= ~e.buttons;
		pad.release &= ~e.buttons;
		if (e.buttons & Buttons_L) pad.l = 0;
		if (e.buttons & Buttons_R) pad.r = 0;
		if (e.leftStick) pad.x1 = pad.y1 = 0;
		if (e.rightStick) pad.x2 = pad.y2 = 0;
	}
}

// WASD -> left stick, Space -> A (jump). Leaves controller / arrow-key input alone otherwise.
static void ApplyKeyboardMovement(PDS_PERIPHERAL& pad, bool focus)
{
	static bool prevSpace = false;
	bool space = focus && Key(VK_SPACE);
	if (focus)
	{
		int mx = (Key('D') ? 1 : 0) - (Key('A') ? 1 : 0);
		int my = (Key('S') ? 1 : 0) - (Key('W') ? 1 : 0); // stick down is positive
		if (mx || my)
		{
			float scale = (mx && my) ? 0.7071f : 1.0f;
			pad.x1 = (short)(mx * 127 * scale);
			pad.y1 = (short)(my * 127 * scale);
		}
	}
	if (space)
	{
		pad.on |= Buttons_A;
		if (!prevSpace) pad.press |= Buttons_A;
	}
	else if (prevSpace && !(pad.on & Buttons_A))
		pad.release |= Buttons_A;
	prevSpace = space;
}

// Sonic's action button (B) from Ctrl, HL's crouch key.
static void ApplyActionKey(PDS_PERIPHERAL& pad, bool focus)
{
	static bool prev = false;
	bool ctrl = focus && Key(VK_CONTROL);
	if (ctrl)
	{
		pad.on |= Buttons_B;
		if (!prev) pad.press |= Buttons_B;
	}
	else if (prev && !(pad.on & Buttons_B))
		pad.release |= Buttons_B;
	prev = ctrl;
}

// Developer > DebugKeys: append a line to camera.log (next to the DLL) whenever something
// that decides first person changes (started afresh each launch). FirstPersonActive() false turns off view, HUD, weapons
// and input together, so this shows which condition a boss or set piece trips.
static void LogCameraState()
{
	const int fp = FirstPersonActive() ? 1 : 0;
	const int type = *(const uint8_t*)0x3B2CAE0;  // active camera: 2 = event camera (IsEventCamera)
	const int mode = *(const int8_t*)0x3B2CADE;   // camera mode (CAMMD_*, E-103 is 0x38)
	const unsigned func = *(const unsigned*)0x3B2CAE4; // camera function: tells apart the 0xFF (custom) modes
	const int control = *(const uint8_t*)0x909FB0;     // 0 = the game has taken the controls away (PadReadOff)
	const int controlP = *(const uint8_t*)0x909FB4;    // same, for player 1 only (PadReadOffP)
	char now[192];
	snprintf(now, sizeof(now), "L%02dA%d char %d state %d fp %d camtype %d cammode 0x%02X func %06X Camera_Mode %d control %d/%d",
		(int)CurrentLevel, (int)CurrentAct, (int)CurrentCharacter, (int)GameState, fp, type, mode & 0xFF, func, (int)Camera_Mode, control, controlP);
	static std::string last;
	if (last == now)
		return;
	last = now;
	static bool started = false;
	if (FILE* f = fopen((g_modPath + "\\camera.log").c_str(), started ? "a" : "w"))
	{
		started = true;
		if (const taskwk* p = playertwp[0])
			fprintf(f, "%u %s player mode %d at %.0f %.0f %.0f\n", (unsigned)GetTickCount(), now, (int)p->mode, p->pos.x, p->pos.y, p->pos.z);
		else
			fprintf(f, "%u %s\n", (unsigned)GetTickCount(), now);
		fclose(f);
	}
}

// Developer > DebugKeys: runtime switches plus a readout of Gamma's collision state.
static void DebugFrame()
{
	if (!g_cfg.debugKeys)
		return;
	LogCameraState();
	static bool prev[4] = {};
	bool* flags[4] = { &g_dbg.drawGamma, &g_dbg.stockCamera, &g_dbg.noWeapons, &g_dbg.sadxHud };
	for (int i = 0; i < 4; i++)
	{
		bool k = GameFocused() && Key(VK_F5 + i);
		if (k && !prev[i]) *flags[i] = !*flags[i];
		prev[i] = k;
	}
	// F9 saves where you stand (per level and act, kept in savedpos.ini next to the DLL),
	// F10 teleports there: e.g. save at a boss, then boot straight into the stage and jump.
	static bool prevSave = false, prevLoad = false;
	bool kSave = GameFocused() && Key(VK_F9), kLoad = GameFocused() && Key(VK_F10);
	static const char* msg = "";
	if (playertwp[0] && GameState == 15)
	{
		char file[MAX_PATH];
		GetFullPathNameA((g_modPath + "\\savedpos.ini").c_str(), MAX_PATH, file, nullptr); // INI calls want a full path
		char sec[32];
		snprintf(sec, sizeof(sec), "L%02dA%d", (int)CurrentLevel, (int)CurrentAct);
		if (kSave && !prevSave)
		{
			char v[96];
			snprintf(v, sizeof(v), "%f %f %f %f", playertwp[0]->pos.x, playertwp[0]->pos.y, playertwp[0]->pos.z, g_view.yaw);
			WritePrivateProfileStringA(sec, "pos", v, file);
			msg = "position saved";
		}
		if (kLoad && !prevLoad)
		{
			char v[96] = "";
			GetPrivateProfileStringA(sec, "pos", "", v, sizeof(v), file);
			float x, y, z, yaw;
			if (sscanf(v, "%f %f %f %f", &x, &y, &z, &yaw) == 4)
			{
				playertwp[0]->pos = { x, y, z };
				if (playermwp[0]) playermwp[0]->spd = { 0, 0, 0 };
				g_view.yaw = yaw;
				msg = "teleported";
			}
			else
				msg = "nothing saved for this level/act";
		}
	}
	prevSave = kSave;
	prevLoad = kLoad;
	static int hitFrames = 0, lastRings = 0;
	unsigned twpFlag = 0, cwpFlag = 0, cwpId = 0xFF;
	bool sameTask = false;
	if (playertwp[0])
	{
		twpFlag = (unsigned short)playertwp[0]->flag;
		if (colliwk* c = playertwp[0]->cwp)
		{
			cwpFlag = *((uint8_t*)c + 4);
			cwpId = c->id;
			sameTask = c->mytask == playertp[0];
		}
	}
	if (cwpFlag & 1) hitFrames++;
	SetDebugFontSize(16);
	const uint32_t c = 0xFF80FF80;
	Draw_Text(1, 6, c, "F5 draw Gamma   %s", g_dbg.drawGamma ? "ON" : "off");
	Draw_Text(1, 7, c, "F6 stock camera %s", g_dbg.stockCamera ? "ON" : "off");
	Draw_Text(1, 8, c, "F7 no weapons   %s", g_dbg.noWeapons ? "ON" : "off");
	Draw_Text(1, 9, c, "F8 SADX HUD     %s", g_dbg.sadxHud ? "ON" : "off");
	Draw_Text(1, 11, c, "twp flag %04X  cwp id %u flag %02X own %d", twpFlag, cwpId, cwpFlag, sameTask ? 1 : 0);
	Draw_Text(1, 12, c, "hit frames %d  rings %d  traces %d", hitFrames, (int)Rings, g_traceCalls);
	Draw_Text(1, 13, c, "player list %d  game state %d  fp %d", (int)*(short*)0x3B27468, (int)GameState, FirstPersonActive() ? 1 : 0);
	Draw_Text(1, 14, c, "F9 save position  F10 teleport  %s", msg);
	if (FirstPersonActive() && GameState == 15)
		World_DebugDraw(16, c);
	g_traceCalls = 0;
	(void)lastRings;
}

// ------------------------------------------------------------------ exports
extern "C"
{
	__declspec(dllexport) ModInfo SADXModInfo = { ModLoaderVer, nullptr, nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0 };

	__declspec(dllexport) void __cdecl Init(const char* path, const HelperFunctions& helperFunctions)
	{
		g_helper = &helperFunctions;
		g_modPath = path;
		LoadConfig();
		LoadLoaderBindings();
		SetupBoot();
		Camera_Init();
		Audio_Init();
		Audio_HookVoices();
		Weapons_Init();
		Hud_Init();
		PrintDebug("[Freeman] loaded. Level %d act %d, HL path %s\n", g_cfg.level, g_cfg.act, g_cfg.hlPath.c_str());
	}

	// Runs after controllers are polled, before game logic reads them.
	__declspec(dllexport) void __cdecl OnInput()
	{
		static bool prevFire = false, prevAlt = false, prevReload = false, prevKeys[10] = {}, prevQ = false;
		static unsigned prevPad = 0;
		InputState in{};
		bool focus = GameFocused();
		// Edit the source pad, not perG: the game's Control() (0x40FDC0) copies
		// *per[0] into perG[0] after this hook and computes movement from it, so
		// changes made to perG here would be overwritten.
		PDS_PERIPHERAL& pad = per[0] ? *per[0] : perG[0];
		if (FirstPersonActive() && g_cfg.wasd)
		{
			CancelLoaderKeys(pad, focus);
			ApplyKeyboardMovement(pad, focus);
		}
		unsigned held = pad.on;

		if (FirstPersonActive())
		{
			// Controller: R = fire, L = alt-fire, X = reload, Y = next weapon, B = previous weapon.
			// Sonic needs B for his action (spin dash, light speed dash), so for him
			// B goes to the game and Ctrl (HL's crouch key) presses it too.
			bool sonic = CurrentCharacter == Characters_Sonic;
			bool padFire = (held & Buttons_R) || pad.r > 128;
			bool padAlt = (held & Buttons_L) || pad.l > 128;
			bool padReload = (held & Buttons_X) != 0;
			in.fire = padFire || (focus && Key(VK_LBUTTON));
			in.alt = padAlt || (focus && Key(VK_RBUTTON));
			in.reload = padReload || (focus && Key('R'));
			unsigned pressedPad = held & ~prevPad;
			if (pressedPad & Buttons_Y) in.cycle = 1;
			if ((pressedPad & Buttons_B) && !sonic) in.cycle = -1;
			if (focus)
			{
				for (int k = 1; k <= 5; k++)
				{
					bool d = Key('0' + k);
					if (d && !prevKeys[k]) in.selectSlot = k;
					prevKeys[k] = d;
				}
				bool q = Key('Q');
				if (q && !prevQ) in.lastWeapon = true;
				prevQ = q;
				if (g_wheel >= WHEEL_DELTA) in.cycle = -1;
				if (g_wheel <= -WHEEL_DELTA) in.cycle = 1;
			}
			g_wheel = 0;
			prevPad = held;

			// Camera_Frame reads the right stick; grab it before we clear it.
			g_rightX = pad.x2;
			g_rightY = pad.y2;

			if (sonic)
				ApplyActionKey(pad, focus);

			// Gamma's own arm-cannon/lock-on lives on B/X; triggers rotate the stock camera.
			// Strip them so only the HL arsenal reacts (Sonic keeps B for his action).
			unsigned strip = Buttons_X | Buttons_Y | Buttons_L | Buttons_R | Buttons_C | Buttons_D | Buttons_Z;
			if (!sonic)
				strip |= Buttons_B;
			pad.on &= ~strip;
			pad.press &= ~strip;
			pad.release &= ~strip;
			pad.old &= ~strip;
			pad.l = pad.r = 0;
			pad.x2 = pad.y2 = 0;
		}
		else
		{
			prevPad = held;
			g_wheel = 0;
		}
		// Accumulate edge triggers until OnFrame consumes them.
		in.firePressed = g_in.firePressed || (in.fire && !prevFire);
		in.altPressed = g_in.altPressed || (in.alt && !prevAlt);
		in.reloadPressed = g_in.reloadPressed || (in.reload && !prevReload);
		if (!in.selectSlot) in.selectSlot = g_in.selectSlot;
		if (!in.cycle) in.cycle = g_in.cycle;
		in.lastWeapon = in.lastWeapon || g_in.lastWeapon;
		prevFire = in.fire;
		prevAlt = in.alt;
		prevReload = in.reload;
		g_in = in;
	}

	// Mod loader callback just before the frame's EndScene: draw the HUD over everything.
	__declspec(dllexport) void __cdecl OnRenderSceneEnd()
	{
		Fx_Flush(); // world-space effects queued by Weapons_Draw, after the rest of the world
		Hud_Draw();
	}

	__declspec(dllexport) void __cdecl OnFrame()
	{
		static Sint16 lastRings = 0;
		EnsureMouseHook();
		UpdateCapture();
		Camera_Frame();
		if (FirstPersonActive() && Rings > lastRings && GameState == 15)
			Weapons_OnRingPickup(Rings - lastRings);
		lastRings = Rings;
		Weapons_Frame();
		World_Frame();
		Weapons_DrawHud();
		DebugFrame();
		g_in.firePressed = g_in.altPressed = g_in.reloadPressed = false;
		g_in.selectSlot = 0;
		g_in.cycle = 0;
		g_in.lastWeapon = false;
	}
}
