// Minimal XAudio2 player for WAV files read from the user's own Half-Life
// install (<hlPath>/valve/sound/...). Nothing is bundled with the mod.
#include "common.h"
#include <xaudio2.h>
#include <unordered_map>
#include <vector>
#include <stdio.h>

struct WavData
{
	WAVEFORMATEX fmt{};
	std::vector<uint8_t> pcm;
	bool ok = false;
};

static IXAudio2* g_xa = nullptr;
static IXAudio2MasteringVoice* g_master = nullptr;
static std::unordered_map<std::string, WavData> g_cache;

struct Voice
{
	IXAudio2SourceVoice* v = nullptr;
	bool loop = false;
	int handle = 0;
};
static Voice g_voices[48];
static int g_nextHandle = 1;

static WavData& Load(const char* rel)
{
	auto it = g_cache.find(rel);
	if (it != g_cache.end())
		return it->second;
	WavData& w = g_cache[rel];
	std::string path = g_cfg.hlPath + "\\valve\\sound\\" + rel;
	for (auto& c : path)
		if (c == '/') c = '\\';
	FILE* f = fopen(path.c_str(), "rb");
	if (!f)
	{
		PrintDebug("[Freeman] missing sound %s\n", path.c_str());
		return w;
	}
	std::vector<uint8_t> buf;
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf.resize(sz);
	fread(buf.data(), 1, sz, f);
	fclose(f);
	if (sz < 12 || memcmp(buf.data(), "RIFF", 4) || memcmp(buf.data() + 8, "WAVE", 4))
		return w;
	size_t p = 12;
	bool haveFmt = false;
	while (p + 8 <= (size_t)sz)
	{
		uint32_t id, len;
		memcpy(&id, &buf[p], 4);
		memcpy(&len, &buf[p + 4], 4);
		size_t body = p + 8;
		if (body + len > (size_t)sz)
			len = (uint32_t)(sz - body);
		if (!memcmp(&buf[p], "fmt ", 4) && len >= 16)
		{
			memcpy(&w.fmt, &buf[body], 16);
			w.fmt.cbSize = 0;
			haveFmt = true;
		}
		else if (!memcmp(&buf[p], "data", 4))
		{
			w.pcm.assign(buf.begin() + body, buf.begin() + body + len);
		}
		p = body + len + (len & 1);
	}
	w.ok = haveFmt && w.fmt.wFormatTag == WAVE_FORMAT_PCM && !w.pcm.empty();
	return w;
}

void Audio_Init()
{
	if (!g_cfg.sounds)
		return;
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	if (FAILED(XAudio2Create(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR)))
	{
		g_xa = nullptr;
		return;
	}
	if (FAILED(g_xa->CreateMasteringVoice(&g_master)))
	{
		g_xa->Release();
		g_xa = nullptr;
	}
}

static void Reap()
{
	for (auto& v : g_voices)
	{
		if (v.v && !v.loop)
		{
			XAUDIO2_VOICE_STATE st;
			v.v->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
			if (st.BuffersQueued == 0)
			{
				v.v->DestroyVoice();
				v.v = nullptr;
			}
		}
	}
}

static int Start(const char* rel, float vol, float pitch, bool loop)
{
	if (!g_xa)
		return 0;
	Reap();
	WavData& w = Load(rel);
	if (!w.ok)
		return 0;
	Voice* slot = nullptr;
	for (auto& v : g_voices)
		if (!v.v) { slot = &v; break; }
	if (!slot)
		return 0;
	if (FAILED(g_xa->CreateSourceVoice(&slot->v, &w.fmt, 0, 4.0f)))
	{
		slot->v = nullptr;
		return 0;
	}
	XAUDIO2_BUFFER b{};
	b.AudioBytes = (UINT32)w.pcm.size();
	b.pAudioData = w.pcm.data();
	b.Flags = XAUDIO2_END_OF_STREAM;
	if (loop)
		b.LoopCount = XAUDIO2_LOOP_INFINITE;
	slot->v->SubmitSourceBuffer(&b);
	slot->v->SetVolume(vol * g_cfg.soundVolume); // SoundVolume in config.ini
	slot->v->SetFrequencyRatio(pitch);
	slot->v->Start();
	slot->loop = loop;
	slot->handle = g_nextHandle++;
	return slot->handle;
}

void Audio_Play(const char* rel, float vol, float pitch) { Start(rel, vol, pitch, false); }
int Audio_PlayLoop(const char* rel, float vol) { return Start(rel, vol, 1.0f, true); }

void Audio_Stop(int handle)
{
	if (!handle)
		return;
	for (auto& v : g_voices)
	{
		if (v.v && v.handle == handle)
		{
			v.v->Stop();
			v.v->DestroyVoice();
			v.v = nullptr;
		}
	}
}

void Audio_SetVolume(int handle, float vol)
{
	if (!handle)
		return;
	for (auto& v : g_voices)
		if (v.v && v.handle == handle)
			v.v->SetVolume(vol * g_cfg.soundVolume);
}

// ------------------------------------------------------------------ HEV voice
// Gamma's voice clips (bank V_E102_E_BANK06 ids 0x513-0x51B, and the SE_EV_* voice-file ids 0x58E-0x5A1) are all
// played through dsPlay_oneshot (0x423D70). When HevVoice is on we play a Half-Life
// HEV suit line instead; if that file can't be loaded, Gamma's own clip plays.
static FunctionHook<signed int, int, int, int, int> dsPlayOneshot_t(dsPlay_oneshot);

static const char* HevLineFor(int tone)
{
	switch (tone)
	{
	case 0x513: return "fvox/acquired.wav";          // B06_00_02 "Pick up"
	case 0x514: return "fvox/position.wav";          // B06_00_03 "Put down"
	case 0x515: return "fvox/range.wav";             // B06_00_04 "Throw"
	case 0x516: return "fvox/north.wav";             // B06_00_05 "Push"
	case 0x517: return "fvox/south.wav";             // B06_00_06 "Pull"
	case 0x518: return "fvox/powermove_on.wav";      // B06_00_07 "Mode change"
	case 0x519: return "fvox/hev_critical_fail.wav"; // B06_00_08 "No time left"
	case 0x51A: return "fvox/weapon_pickup.wav";     // B06_00_09 "Obtained item"
	case 0x51B: return "fvox/weapon_pickup.wav";     // B06_00_10 "Stats increase"
	// SE_BANK_ADX tones (> 0x568) are voice files: SoundData/VOICE_US/WMA/<tone + 0x159>.adx
	case 0x58E: return "fvox/safe_day.wav";          // SE_EV_ADVERTIZE, 1767
	case 0x58F: return "fvox/evacuate_area.wav";     // SE_EV_CARTGOAL, 1768
	case 0x590: return "fvox/bell.wav";              // SE_EV_CARTJUMP, 1769
	case 0x591:                                      // SE_EV_CLEAR, 1770
	case 0x592:                                      // SE_EV_CLEAR_E101, 1771
	case 0x593:                                      // SE_EV_CLEAR_EME, 1772
	case 0x594:                                      // SE_EV_CLEAR_HOT, 1773
	case 0x595:                                      // SE_EV_CLEAR_MT, 1774
	case 0x596: return "fvox/evacuate_area.wav";     // SE_EV_CLEAR_WIND, 1775
	case 0x597: return "fvox/flatline.wav";          // SE_EV_DAMAGE, 1776
	case 0x599: return "fvox/flatline.wav";          // SE_EV_DEAD, 1778 "Mission fail" (any death, incl. pits: 0x4469B0)
	case 0x5A1: return "fvox/near_death.wav";        // SE_EV_TIMEUP, 1786
	default: return nullptr;
	}
}

static signed int __cdecl dsPlayOneshot_r(int tone, int id, int pri, int volofs)
{
	if (g_cfg.hevVoice)
		if (const char* hev = HevLineFor(tone))
			if (Start(hev, 1.0f, 1.0f, false))
				return 1;
	return dsPlayOneshot_t.Original(tone, id, pri, volofs);
}

void Audio_HookVoices()
{
	if (g_cfg.sounds && g_cfg.hevVoice)
		dsPlayOneshot_t.Hook(dsPlayOneshot_r);
}
