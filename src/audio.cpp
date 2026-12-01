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
