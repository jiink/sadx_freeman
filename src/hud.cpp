// Half-Life style HUD drawn with HL's own HUD sprites, read at runtime from the
// user's install (valve/sprites/hud.txt, weapon_*.txt and the .spr files they
// name). Nothing is bundled.
//
// Layout, colours and fade timings follow the Half-Life client HUD: health
// bottom-left (here: rings), suit/armour next to it (here: the stage clock,
// Gamma's time limit draining the suit), ammo bottom-right, the bucket weapon
// menu top-left and the weapon's crosshair in the middle. SADX's own ring/time/lives/score display is hidden
// while this one is active.
#include "common.h"
#include "d3d8.h"
#include <unordered_map>
#include <vector>
#include <stdio.h>
#include <mmsystem.h>

// ------------------------------------------------------------------ sprites (.spr v2)
struct SprFrame { int w = 0, h = 0, pw = 0, ph = 0; std::vector<uint32_t> argb; void* tex = nullptr; };
struct SprFile { bool ok = false; std::vector<SprFrame> frames; void* device = nullptr; };
static std::unordered_map<std::string, SprFile> g_sprs;

static std::string HlFile(const std::string& rel)
{
	std::string p = g_cfg.hlPath + "\\valve\\" + rel;
	for (auto& c : p)
		if (c == '/') c = '\\';
	return p;
}

static bool ReadFile(const std::string& path, std::vector<uint8_t>& out)
{
	FILE* f = fopen(path.c_str(), "rb");
	if (!f)
		return false;
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	bool ok = sz > 0 && sz < 16 * 1024 * 1024;
	if (ok)
	{
		out.resize(sz);
		ok = fread(out.data(), 1, sz, f) == (size_t)sz;
	}
	fclose(f);
	return ok;
}

static SprFile& LoadSpr(const std::string& name)
{
	auto it = g_sprs.find(name);
	if (it != g_sprs.end())
		return it->second;
	SprFile& s = g_sprs[name];
	std::vector<uint8_t> d;
	if (!ReadFile(HlFile("sprites/" + name + ".spr"), d))
	{
		PrintDebug("[Freeman] missing sprite %s\n", name.c_str());
		return s;
	}
	auto I32 = [&](size_t o) { int v = 0; if (o + 4 <= d.size()) memcpy(&v, &d[o], 4); return v; };
	if (d.size() < 42 || memcmp(d.data(), "IDSP", 4) || I32(4) != 2)
		return s;
	int texFormat = I32(12), numFrames = I32(28);
	int palCount = d[40] | (d[41] << 8);
	if (palCount <= 0 || palCount > 256 || 42 + (size_t)palCount * 3 > d.size())
		return s;
	const uint8_t* pal = &d[42];
	size_t o = 42 + palCount * 3;
	for (int f = 0; f < numFrames && f < 64; f++)
	{
		if (I32(o) != 0) break; // frame groups aren't used by HUD sprites
		int w = I32(o + 12), h = I32(o + 16);
		o += 20;
		if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || o + (size_t)w * h > d.size())
			break;
		SprFrame fr;
		fr.w = w; fr.h = h;
		fr.pw = 1; while (fr.pw < w) fr.pw <<= 1;
		fr.ph = 1; while (fr.ph < h) fr.ph <<= 1;
		fr.argb.assign(fr.pw * fr.ph, 0);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
			{
				int i = d[o + y * w + x];
				const uint8_t* c = &pal[(i < palCount ? i : 0) * 3];
				uint32_t a = 0xFF;
				if (texFormat == 2) { c = &pal[(palCount - 1) * 3]; a = i; } // index-alpha
				else if (texFormat == 3 && i == 255) a = 0;                   // alpha-test hole
				fr.argb[y * fr.pw + x] = a ? (a << 24) | (c[0] << 16) | (c[1] << 8) | c[2] : 0;
			}
		o += (size_t)w * h;
		s.frames.push_back(std::move(fr));
	}
	s.ok = !s.frames.empty();
	return s;
}

static void* FrameTexture(void* d, SprFile& s, int frame)
{
	if (s.device != d)
	{
		for (auto& f : s.frames) f.tex = nullptr; // textures belonged to an old device
		s.device = d;
	}
	SprFrame& f = s.frames[frame];
	if (!f.tex)
	{
		void* tex = nullptr;
		if (FAILED(VCall<HRESULT>(d, dev::CreateTexture, (UINT)f.pw, (UINT)f.ph, (UINT)1, (DWORD)0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) || !tex)
			return nullptr;
		D3DLOCKED_RECT lr;
		if (SUCCEEDED(VCall<HRESULT>(tex, 16, (UINT)0, &lr, (const RECT*)nullptr, (DWORD)0)))
		{
			for (int y = 0; y < f.ph; y++)
				memcpy((uint8_t*)lr.pBits + y * lr.Pitch, &f.argb[y * f.pw], f.pw * 4);
			VCall<HRESULT>(tex, 17, (UINT)0);
		}
		f.tex = tex;
	}
	return f.tex;
}

// ------------------------------------------------------------------ sprite lists (hud.txt, weapon_*.txt)
struct SprRect { std::string file; int x = 0, y = 0, w = 0, h = 0; bool ok = false; };
using SprList = std::unordered_map<std::string, SprRect>; // name -> rect, for one resolution

// Entries look like "name  res  file  x y w h"; keep the ones for `res`.
static bool LoadList(const char* rel, int res, SprList& out)
{
	std::vector<uint8_t> d;
	if (!ReadFile(HlFile(rel), d))
		return false;
	std::string text(d.begin(), d.end());
	size_t p = 0;
	while (p < text.size())
	{
		size_t e = text.find('\n', p);
		if (e == std::string::npos) e = text.size();
		std::string line = text.substr(p, e - p);
		p = e + 1;
		size_t c = line.find("//");
		if (c != std::string::npos) line.resize(c);
		char name[64], file[128];
		int r, x, y, w, h;
		if (sscanf(line.c_str(), "%63s %d %127s %d %d %d %d", name, &r, file, &x, &y, &w, &h) == 7 && r == res)
		{
			SprRect& s = out[name];
			s.file = file; s.x = x; s.y = y; s.w = w; s.h = h; s.ok = true;
		}
	}
	return !out.empty();
}

// ------------------------------------------------------------------ state
static int g_res = 0;                 // sprite resolution set in use (320/640/1280/2560)
static SprList g_hud;
static std::unordered_map<std::string, SprList> g_weaponLists;
static bool g_ready = false, g_checked = false;
static int g_scrW = 640, g_scrH = 480, g_ox = 0, g_oy = 0;
static int g_fontH = 24, g_digitW = 20;
static void* g_dev = nullptr;

static constexpr uint32_t kYellow = 0xFFA000, kRed = 0xFF1010, kGreen = 0x00A000;
static constexpr int kMinAlpha = 100;
static constexpr float kFadeTime = 100.0f;

static int ResFor(int w, int h)
{
	// Same choice the HL25 client makes.
	if (w > 2560 && h > 1600) return 2560;
	if (w >= 1280 && h > 720) return 1280;
	return w >= 640 ? 640 : 320;
}

static void SetRes(int res)
{
	if (res == g_res)
		return;
	g_res = res;
	g_hud.clear();
	g_weaponLists.clear();
	if (!LoadList("sprites/hud.txt", res, g_hud) && res > 640)
	{
		// Pre-25th-anniversary installs only have the 320/640 sets.
		g_res = 640;
		LoadList("sprites/hud.txt", 640, g_hud);
	}
	g_ready = g_hud.count("number_0") && LoadSpr(g_hud["number_0"].file).ok;
	if (g_ready)
	{
		g_fontH = g_hud["number_0"].h;
		g_digitW = g_hud["number_0"].w;
	}
}

static const SprRect& Hud(const char* name)
{
	static const SprRect none;
	auto it = g_hud.find(name);
	return it != g_hud.end() ? it->second : none;
}

static const SprRect& WeaponSpr(const char* list, const char* name)
{
	static const SprRect none;
	auto it = g_weaponLists.find(list);
	if (it == g_weaponLists.end())
	{
		it = g_weaponLists.emplace(list, SprList()).first;
		LoadList((std::string("sprites/") + list + ".txt").c_str(), g_res, it->second);
	}
	auto r = it->second.find(name);
	return r != it->second.end() ? r->second : none;
}

// ------------------------------------------------------------------ 2D drawing
struct Vtx2D { float x, y, z, rhw; uint32_t c; float u, v; };
static const DWORD kFVF2D = 0x004 | 0x040 | 0x100; // XYZRHW | DIFFUSE | TEX1
static bool g_texturedMode = true;

static void TexturedMode(bool on)
{
	if (on == g_texturedMode)
		return;
	g_texturedMode = on;
	DWORD op = on ? D3DTOP_MODULATE : D3DTOP_SELECTARG2;
	VCall<HRESULT>(g_dev, dev::SetTextureStageState, (DWORD)0, D3DTSS_COLOROP, op);
	VCall<HRESULT>(g_dev, dev::SetTextureStageState, (DWORD)0, D3DTSS_ALPHAOP, op);
}

static void Quad(float x, float y, float w, float h, uint32_t argb, float u0 = 0, float v0 = 0, float u1 = 0, float v1 = 0)
{
	x += g_ox - 0.5f;
	y += g_oy - 0.5f;
	Vtx2D v[6] = {
		{ x, y, 0, 1, argb, u0, v0 }, { x + w, y, 0, 1, argb, u1, v0 }, { x, y + h, 0, 1, argb, u0, v1 },
		{ x + w, y, 0, 1, argb, u1, v0 }, { x + w, y + h, 0, 1, argb, u1, v1 }, { x, y + h, 0, 1, argb, u0, v1 },
	};
	VCall<HRESULT>(g_dev, dev::DrawPrimitiveUP, D3DPT_TRIANGLELIST, (UINT)2, (const void*)v, (UINT)sizeof(Vtx2D));
}

static uint32_t Scale(uint32_t rgb, int a)
{
	a = a < 0 ? 0 : a > 255 ? 255 : a;
	uint32_t r = ((rgb >> 16) & 0xFF) * a / 255, g = ((rgb >> 8) & 0xFF) * a / 255, b = (rgb & 0xFF) * a / 255;
	return (r << 16) | (g << 8) | b;
}

// Additive sprite draw tinted by rgb (like SPR_Set + SPR_DrawAdditive). `cutTop` skips rows.
static void DrawSpr(const SprRect& r, int x, int y, uint32_t rgb, int cutTop = 0)
{
	if (!r.ok || cutTop >= r.h)
		return;
	SprFile& s = LoadSpr(r.file);
	if (!s.ok)
		return;
	const SprFrame& f = s.frames[0];
	void* tex = FrameTexture(g_dev, s, 0);
	if (!tex)
		return;
	TexturedMode(true);
	VCall<HRESULT>(g_dev, dev::SetTexture, (DWORD)0, tex);
	float u0 = (float)r.x / f.pw, v0 = (float)(r.y + cutTop) / f.ph;
	float u1 = (float)(r.x + r.w) / f.pw, v1 = (float)(r.y + r.h) / f.ph;
	Quad((float)x, (float)(y + cutTop), (float)r.w, (float)(r.h - cutTop), 0xFF000000 | rgb, u0, v0, u1, v1);
}

// FillRGBA: additive, alpha-weighted.
static void Fill(int x, int y, int w, int h, uint32_t rgb, int a)
{
	if (w <= 0 || h <= 0)
		return;
	TexturedMode(false);
	Quad((float)x, (float)y, (float)w, (float)h, ((uint32_t)(a < 0 ? 0 : a > 255 ? 255 : a) << 24) | rgb);
}

enum { NUM_DRAWZERO = 1, NUM_2DIGITS = 2, NUM_3DIGITS = 4, NUM_LEADZERO = 8 };

// HL's sprite digits: right-aligned in a fixed number of cells; returns the x after the number.
static int DrawNumber(int x, int y, int flags, int n, uint32_t rgb)
{
	int cells = (flags & NUM_3DIGITS) ? 3 : (flags & NUM_2DIGITS) ? 2 : 1;
	if (n < 0) n = 0;
	if (n > 999) n = 999;
	int digits = n >= 100 ? 3 : n >= 10 ? 2 : 1;
	if (digits > cells) cells = digits;
	if (n == 0 && !(flags & (NUM_DRAWZERO | NUM_LEADZERO)))
		return x + cells * g_digitW;
	for (int c = cells - 1; c >= 0; c--)
	{
		int place = c == 2 ? 100 : c == 1 ? 10 : 1;
		bool show = c < digits || (flags & NUM_LEADZERO);
		if (show)
		{
			char name[16];
			snprintf(name, sizeof(name), "number_%d", (n / place) % 10);
			DrawSpr(Hud(name), x, y, rgb);
		}
		x += g_digitW;
	}
	return x;
}

// ------------------------------------------------------------------ elements
static float g_dt = 0;
static float g_healthFade = 0, g_timeFade = 0, g_ammoFade = 0;
static int g_lastRings = -1, g_lastTime = -1, g_lastCur = -1, g_lastClip = -1;
static int g_timeMax = 1;

static void DrawHealth()
{
	int rings = Rings;
	if (rings != g_lastRings)
	{
		if (g_lastRings >= 0) g_healthFade = kFadeTime;
		g_lastRings = rings;
	}
	int a = kMinAlpha;
	if (g_healthFade > 0)
	{
		g_healthFade = fmaxf(0, g_healthFade - g_dt * 20.0f);
		a = kMinAlpha + (int)(g_healthFade / kFadeTime * 128);
	}
	// No rings means the next hit kills you: that's Half-Life's "low health" state.
	uint32_t col = rings > 0 ? kYellow : 0xFA0000;
	if (rings == 0) a = 255;
	uint32_t rgb = Scale(col, a);

	const SprRect& cross = Hud("cross");
	int y = g_scrH - g_fontH - g_fontH / 2;
	int x = cross.w / 2;
	DrawSpr(cross, x, y, rgb);
	x = cross.w + g_digitW / 2;
	y += (int)(g_fontH * 0.2f);
	x = DrawNumber(x, y, NUM_3DIGITS | NUM_DRAWZERO, rings, rgb);
	x += g_digitW / 2;
	Fill(x, y, g_digitW / 10 > 0 ? g_digitW / 10 : 1, g_fontH, kYellow, a);
}

// Stage clock in the suit/armour slot. For Gamma it's his time limit, and the
// suit icon drains as it runs out.
static void DrawTime()
{
	int secs = TimeMinutes * 60 + TimeSeconds;
	// Gamma's clock counts down (a time limit); everyone else's counts up, so for
	// them the suit stays full and never turns red.
	bool countdown = CurrentCharacter == Characters_Gamma;
	if (g_lastTime < 0 || secs > g_timeMax) g_timeMax = secs > 0 ? secs : 1;
	if (countdown && g_lastTime >= 0 && secs > g_lastTime + 1) g_timeFade = kFadeTime; // bonus time added
	g_lastTime = secs;
	int a = kMinAlpha;
	if (g_timeFade > 0)
	{
		g_timeFade = fmaxf(0, g_timeFade - g_dt * 20.0f);
		a = kMinAlpha + (int)(g_timeFade / kFadeTime * 128);
	}
	bool low = countdown && secs <= 15;
	uint32_t rgb = Scale(low ? 0xFA0000 : kYellow, low ? 255 : a);

	const SprRect& empty = Hud("suit_empty");
	const SprRect& full = Hud("suit_full");
	int y = g_scrH - g_fontH - g_fontH / 2;
	int x = g_scrW / 5;
	int off = empty.h / 6;
	DrawSpr(empty, x, y - off, rgb);
	float frac = countdown ? fminf(fmaxf((float)secs / g_timeMax, 0), 1) : 1.0f;
	DrawSpr(full, x, y - off, rgb, (int)(full.h * (1.0f - frac)));
	x += empty.w;
	y += (int)(g_fontH * 0.2f);
	x = DrawNumber(x, y, NUM_2DIGITS | NUM_DRAWZERO, TimeMinutes, rgb);
	// Colon: two dots the width of HL's divider bar.
	int dot = g_digitW / 5 > 0 ? g_digitW / 5 : 1;
	x += dot / 2;
	Fill(x, y + g_fontH / 4, dot, dot, low ? 0xFA0000 : kYellow, low ? 255 : a);
	Fill(x, y + g_fontH * 3 / 4 - dot, dot, dot, low ? 0xFA0000 : kYellow, low ? 255 : a);
	x += dot + dot / 2;
	DrawNumber(x, y, NUM_2DIGITS | NUM_LEADZERO, TimeSeconds, rgb);
}

static void DrawAmmo(const HudInfo& info)
{
	const HudWeapon& w = info.w[info.cur];
	if (info.cur != g_lastCur || w.clip != g_lastClip)
	{
		g_ammoFade = 200.0f;
		g_lastCur = info.cur;
		g_lastClip = w.clip;
	}
	int a = (int)fmaxf(kMinAlpha, g_ammoFade);
	if (g_ammoFade > 0) g_ammoFade -= g_dt * 20.0f;
	if (w.ammo1 < 0 && w.ammo2 < 0)
		return;
	uint32_t rgb = Scale(kYellow, a);
	int y = g_scrH - g_fontH - g_fontH / 2 + (int)(g_fontH * 0.2f);
	if (w.ammo1 >= 0)
	{
		const SprRect& icon = WeaponSpr(w.sprites, "ammo");
		int x;
		if (w.clip >= 0)
		{
			x = g_scrW - 8 * g_digitW - icon.w;
			x = DrawNumber(x, y, NUM_3DIGITS | NUM_DRAWZERO, w.clip, rgb);
			x += g_digitW / 2;
			int bar = g_digitW / 10 > 0 ? g_digitW / 10 : 1;
			Fill(x, y, bar, g_fontH, kYellow, a);
			x += bar + g_digitW / 2;
			x = DrawNumber(x, y, NUM_3DIGITS | NUM_DRAWZERO, w.ammo1, rgb);
		}
		else
		{
			x = g_scrW - 4 * g_digitW - icon.w;
			x = DrawNumber(x, y, NUM_3DIGITS | NUM_DRAWZERO, w.ammo1, rgb);
		}
		DrawSpr(icon, x, y - icon.h / 8, rgb);
	}
	if (w.ammo2 > 0)
	{
		const SprRect& icon = WeaponSpr(w.sprites, "ammo2");
		y -= g_fontH + g_fontH / 4;
		int x = g_scrW - 4 * g_digitW - icon.w;
		x = DrawNumber(x, y, NUM_3DIGITS | NUM_DRAWZERO, w.ammo2, rgb);
		DrawSpr(icon, x, y - icon.h / 8, rgb);
	}
}

// Green for what's left, dim amber for the rest.
static int DrawBar(int x, int y, int width, int height, float f)
{
	f = fminf(fmaxf(f, 0), 1);
	if (f > 0)
	{
		int w = (int)(f * width);
		if (w <= 0) w = 1;
		Fill(x, y, w, height, kGreen, 255);
		x += w;
		width -= w;
	}
	Fill(x, y, width, height, kYellow, 128);
	return x + width;
}

static void DrawWeaponList(const HudInfo& info)
{
	const int kSlots = 5;
	int scale = g_res >= 2560 ? 4 : g_res >= 1280 ? 3 : g_res >= 640 ? 2 : 1;
	int abW = 10 * scale, abH = 2 * scale;
	const SprRect& bucket0 = Hud("bucket1");
	int bw = bucket0.w, bh = bucket0.h;
	int activeSlot = info.w[info.cur].slot;
	auto At = [&](int slot, int pos) -> const HudWeapon* {
		for (int i = 0; i < info.count; i++)
			if (info.w[i].slot == slot && info.w[i].pos == pos) return &info.w[i];
		return nullptr;
	};
	auto FirstWidth = [&](int slot) {
		for (int p = 0; p < 5; p++)
			if (const HudWeapon* w = At(slot, p)) { const SprRect& r = WeaponSpr(w->sprites, "weapon_s"); if (r.ok) return r.w; }
		return bw;
	};

	// Top row: slot numbers.
	int x = 10, y = 10;
	for (int i = 0; i < kSlots; i++)
	{
		char name[16];
		snprintf(name, sizeof(name), "bucket%d", i + 1);
		DrawSpr(Hud(name), x, y, kYellow);
		x += (i == activeSlot ? FirstWidth(i) : bw) + 5;
	}

	// Columns: pictures for the open slot, small boxes for the others.
	x = 10;
	for (int i = 0; i < kSlots; i++)
	{
		y = bh + 10;
		if (i == activeSlot)
		{
			for (int p = 0; p < 5; p++)
			{
				const HudWeapon* w = At(i, p);
				if (!w) continue;
				const SprRect& on = WeaponSpr(w->sprites, "weapon_s");
				if (w == &info.w[info.cur])
				{
					DrawSpr(on, x, y, kYellow);
					DrawSpr(Hud("selection"), x, y, kYellow);
				}
				else
					DrawSpr(WeaponSpr(w->sprites, "weapon"), x, y, w->hasAmmo ? Scale(kYellow, 192) : Scale(kRed, 128));
				if (w->ammo1 > 0)
				{
					int bx = DrawBar(x + abW / 2, y, abW, abH, (float)w->ammo1 / w->max1);
					if (w->ammo2 >= 0)
						DrawBar(bx + 5, y, abW, abH, (float)w->ammo2 / w->max2);
				}
				y += (on.ok ? on.h : bh) + 5;
			}
			x += FirstWidth(i) + 5;
		}
		else
		{
			for (int p = 0; p < 5; p++)
			{
				const HudWeapon* w = At(i, p);
				if (!w) continue;
				Fill(x, y, bw, bh, w->hasAmmo ? kYellow : kRed, w->hasAmmo ? 128 : 96);
				y += bh + 5;
			}
			x += bw + 5;
		}
	}
}

static void DrawCrosshair(const HudInfo& info)
{
	const char* list = info.w[info.cur].sprites;
	const SprRect* r = &WeaponSpr(list, "crosshair");
	if (info.zoomed && WeaponSpr(list, "zoom").ok)
		r = &WeaponSpr(list, "zoom");
	if (r->ok)
		DrawSpr(*r, g_scrW / 2 - r->w / 2, g_scrH / 2 - r->h / 2, 0xFFFFFF);
}

// ------------------------------------------------------------------ hiding SADX's HUD
// Hook the drawing routines themselves, not HudDisplayRingTimeLife_Check: the check also
// updates two visibility flags (0x3B0F150, 0x3B0EF49) that other code reads.
static FunctionHook<void> RingTimeLife_t(HudDisplayRingTimeLife);
static FunctionHook<void> ScoreOrTimer_t(HudDisplayScoreOrTimer);

static bool HlHudActive() { return !g_dbg.sadxHud && g_cfg.hlHud && Hud_Ready() && FirstPersonActive(); }

static void __cdecl RingTimeLife_r()
{
	if (!HlHudActive())
		RingTimeLife_t.Original();
}
static void __cdecl ScoreOrTimer_r()
{
	if (!HlHudActive())
		ScoreOrTimer_t.Original();
}

// ------------------------------------------------------------------ public
void Hud_Init()
{
	RingTimeLife_t.Hook(RingTimeLife_r);
	ScoreOrTimer_t.Hook(ScoreOrTimer_r);
}

bool Hud_Ready()
{
	if (!g_checked)
	{
		// Before the first frame we don't know the resolution yet; the 640 set tells us if the files exist.
		g_checked = true;
		SetRes(640);
	}
	return g_ready;
}

void Hud_Draw()
{
	static DWORD lastTick = 0;
	DWORD now = timeGetTime();
	g_dt = lastTick ? fminf((now - lastTick) / 1000.0f, 0.1f) : 0;
	lastTick = now;

	void* d = Direct3D_Device;
	if (!d || g_dbg.sadxHud || !g_cfg.hlHud || !FirstPersonActive() || GameState == 16 || !Hud_Ready())
		return;
	g_dev = d;

	SavedState st;
	st.Save(d);
	g_ox = st.vp.X; g_oy = st.vp.Y;
	g_scrW = st.vp.Width; g_scrH = st.vp.Height;
	SetRes(ResFor(g_scrW, g_scrH));
	if (!g_ready) { st.Restore(d); return; }

	auto RS = [&](D3DRENDERSTATETYPE s, DWORD v) { VCall<HRESULT>(d, dev::SetRenderState, s, v); };
	auto TS = [&](D3DTEXTURESTAGESTATETYPE s, DWORD v) { VCall<HRESULT>(d, dev::SetTextureStageState, (DWORD)0, s, v); };
	RS(D3DRS_ZENABLE, FALSE);
	RS(D3DRS_ZWRITEENABLE, FALSE);
	RS(D3DRS_CULLMODE, D3DCULL_NONE);
	RS(D3DRS_LIGHTING, FALSE);
	RS(D3DRS_FOGENABLE, FALSE);
	RS(D3DRS_SPECULARENABLE, FALSE);
	RS(D3DRS_FILLMODE, D3DFILL_SOLID);
	RS(D3DRS_ALPHATESTENABLE, FALSE);
	RS(D3DRS_ALPHABLENDENABLE, TRUE);
	RS(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA); // HL draws HUD sprites and fills additively
	RS(D3DRS_DESTBLEND, D3DBLEND_ONE);
	TS(D3DTSS_COLOROP, D3DTOP_MODULATE);
	TS(D3DTSS_COLORARG1, D3DTA_TEXTURE);
	TS(D3DTSS_COLORARG2, D3DTA_DIFFUSE);
	TS(D3DTSS_ALPHAOP, D3DTOP_MODULATE);
	TS(D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
	TS(D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
	TS(D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
	TS(D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
	TS(D3DTSS_MAGFILTER, D3DTEXF_POINT);
	TS(D3DTSS_MINFILTER, D3DTEXF_POINT);
	TS(D3DTSS_MIPFILTER, D3DTEXF_NONE);
	TS(D3DTSS_TEXCOORDINDEX, 0);
	TS(D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	VCall<HRESULT>(d, dev::SetTextureStageState, (DWORD)1, D3DTSS_COLOROP, (DWORD)D3DTOP_DISABLE);
	VCall<HRESULT>(d, dev::SetTextureStageState, (DWORD)1, D3DTSS_ALPHAOP, (DWORD)D3DTOP_DISABLE);
	VCall<HRESULT>(d, dev::SetVertexShader, kFVF2D);
	g_texturedMode = true;

	HudInfo info;
	Weapons_GetHudInfo(info);
	DrawCrosshair(info);
	DrawHealth();
	DrawTime();
	DrawAmmo(info);
	if (info.listOpen)
		DrawWeaponList(info);

	st.Restore(d);
}
