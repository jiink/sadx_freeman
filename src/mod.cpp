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
	g_cfg.level = (int)F("Developer", "Level", LevelIDs_FinalEgg);
	g_cfg.act = (int)F("Developer", "Act", -1);
	g_cfg.hlSens = F("Controls", "Sensitivity", 3.0f);
	g_cfg.mouseSens = F("Controls", "MouseScale", 1.0f);
	g_cfg.stickSens = F("Controls", "StickScale", 1.0f);
	g_cfg.invertY = B("Controls", "InvertY", false);
	g_cfg.fov = F("View", "FOV", 90);
	g_cfg.eyeHeight = F("View", "EyeHeight", 14.0f);
	g_cfg.viewmodels = B("View", "Viewmodels", true);
	g_cfg.viewmodelFov = F("View", "ViewmodelFOV", 90);
	g_cfg.hlHud = B("View", "HalfLifeHud", true);
	g_cfg.sounds = B("HalfLife", "Sounds", true);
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
	if (act < 0)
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
	CurrentCharacter = Characters_Gamma;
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

// Developer > DebugKeys: runtime switches plus a readout of Gamma's collision state.
static void DebugFrame()
{
	if (!g_cfg.debugKeys)
		return;
	static bool prev[4] = {};
	bool* flags[4] = { &g_dbg.drawGamma, &g_dbg.stockCamera, &g_dbg.noWeapons, &g_dbg.sadxHud };
	for (int i = 0; i < 4; i++)
	{
		bool k = GameFocused() && Key(VK_F5 + i);
		if (k && !prev[i]) *flags[i] = !*flags[i];
		prev[i] = k;
	}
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
		SetupBoot();
		Camera_Init();
		Audio_Init();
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
		PDS_PERIPHERAL& pad = perG[0];
		unsigned held = pad.on;

		if (FirstPersonActive())
		{
			// Controller: R = fire, L = alt-fire, X = reload, Y = next weapon, B = previous weapon.
			bool padFire = (held & Buttons_R) || pad.r > 128;
			bool padAlt = (held & Buttons_L) || pad.l > 128;
			bool padReload = (held & Buttons_X) != 0;
			in.fire = padFire || (focus && Key(VK_LBUTTON));
			in.alt = padAlt || (focus && Key(VK_RBUTTON));
			in.reload = padReload || (focus && Key('R'));
			unsigned pressedPad = held & ~prevPad;
			if (pressedPad & Buttons_Y) in.cycle = 1;
			if (pressedPad & Buttons_B) in.cycle = -1;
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

			// Gamma's own arm-cannon/lock-on lives on B/X; triggers rotate the stock camera.
			// Strip them so only the HL arsenal reacts.
			const unsigned strip = Buttons_B | Buttons_X | Buttons_Y | Buttons_L | Buttons_R | Buttons_C | Buttons_D | Buttons_Z;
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
		Weapons_DrawHud();
		DebugFrame();
		g_in.firePressed = g_in.altPressed = g_in.reloadPressed = false;
		g_in.selectSlot = 0;
		g_in.cycle = 0;
		g_in.lastWeapon = false;
	}
}
