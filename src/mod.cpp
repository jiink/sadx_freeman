// Entry points for the SADX Mod Loader.
#include "common.h"

ModConfig g_cfg;
const HelperFunctions* g_helper = nullptr;
std::string g_modPath;
InputState g_in{};
long g_mouseDX = 0, g_mouseDY = 0;
static long g_wheel = 0;
static bool g_mouseLeft = false, g_mouseRight = false;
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

static void LoadConfig()
{
	std::string path = g_modPath + "\\config.ini";
	char buf[512];
	auto S = [&](const char* key, const char* def) {
		GetPrivateProfileStringA("Freeman", key, def, buf, sizeof(buf), path.c_str());
		return Trim(buf);
	};
	auto F = [&](const char* key, float def) {
		std::string v = S(key, "");
		return v.empty() ? def : (float)atof(v.c_str());
	};
	g_cfg.bootToLevel = F("BootToLevel", 1) != 0;
	g_cfg.level = (int)F("Level", LevelIDs_FinalEgg);
	g_cfg.act = (int)F("Act", 2);
	g_cfg.eyeHeight = F("EyeHeight", 14.0f);
	g_cfg.hlSens = F("Sensitivity", 3.0f);
	g_cfg.mouseSens = F("MouseScale", 1.0f);
	g_cfg.stickSens = F("StickScale", 1.0f);
	g_cfg.invertY = F("InvertY", 0) != 0;
	g_cfg.fov = F("FOV", 0);
	g_cfg.sounds = F("Sounds", 1) != 0;
	g_cfg.hlPath = S("HalfLifePath", "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Half-Life");
}

// ------------------------------------------------------------------ boot straight into a stage as Gamma
static void SetupBoot()
{
	if (!g_cfg.bootToLevel)
		return;
	// Same patches the mod loader's TestSpawn (-l/-a/-c) applies.
	CurrentLevel = (Sint16)g_cfg.level;
	CurrentAct = (Sint8)g_cfg.act;
	CurrentCharacter = Characters_Gamma;
	WriteData<5>(reinterpret_cast<void*>(0x00415007), static_cast<uint8_t>(0x90u)); // keep CurrentCharacter
	WriteJump(LoadPlayerMotionData, (void*)0x5034A0);
	WriteData(reinterpret_cast<GameModes*>(0x0040C10C), GameModes_Trial);         // skip menus
}

// ------------------------------------------------------------------ raw mouse
static LRESULT CALLBACK WndProc_r(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg)
	{
	case WM_INPUT:
	{
		RAWINPUT ri;
		UINT sz = sizeof(ri);
		if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE)
		{
			if (!(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
			{
				g_mouseDX += ri.data.mouse.lLastX;
				g_mouseDY += ri.data.mouse.lLastY;
			}
			USHORT f = ri.data.mouse.usButtonFlags;
			if (f & RI_MOUSE_LEFT_BUTTON_DOWN) g_mouseLeft = true;
			if (f & RI_MOUSE_LEFT_BUTTON_UP) g_mouseLeft = false;
			if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) g_mouseRight = true;
			if (f & RI_MOUSE_RIGHT_BUTTON_UP) g_mouseRight = false;
			if (f & RI_MOUSE_WHEEL) g_wheel += (SHORT)ri.data.mouse.usButtonData;
		}
		break;
	}
	case WM_KILLFOCUS:
		g_mouseLeft = g_mouseRight = false;
		break;
	}
	return CallWindowProcA(g_origWndProc, h, msg, wp, lp);
}

static void EnsureMouseHook()
{
	HWND h = WindowHandle;
	if (!h || h == g_hookedWnd)
		return;
	g_hookedWnd = h;
	g_origWndProc = (WNDPROC)SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)WndProc_r);
	RAWINPUTDEVICE rid{ 0x01, 0x02, 0, h }; // generic desktop / mouse
	RegisterRawInputDevices(&rid, 1, sizeof(rid));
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
	if (want)
	{
		RECT r;
		GetClientRect(g_hookedWnd, &r);
		POINT a{ r.left, r.top }, b{ r.right, r.bottom };
		ClientToScreen(g_hookedWnd, &a);
		ClientToScreen(g_hookedWnd, &b);
		POINT c{ (a.x + b.x) / 2, (a.y + b.y) / 2 };
		SetCursorPos(c.x, c.y);
		RECT tiny{ c.x, c.y, c.x + 1, c.y + 1 };
		ClipCursor(&tiny);
		if (!g_captured)
		{
			while (ShowCursor(FALSE) >= 0) {}
			g_captured = true;
		}
	}
	else if (g_captured)
	{
		ClipCursor(nullptr);
		while (ShowCursor(TRUE) < 0) {}
		g_captured = false;
	}
}

static bool Key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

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
			in.fire = padFire || (focus && g_mouseLeft);
			in.alt = padAlt || (focus && g_mouseRight);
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
		g_in.firePressed = g_in.altPressed = g_in.reloadPressed = false;
		g_in.selectSlot = 0;
		g_in.cycle = 0;
		g_in.lastWeapon = false;
	}
}
