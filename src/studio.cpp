// Half-Life 1 studio model (.mdl v10) viewmodels, read at runtime from the
// user's own install (<hlPath>/valve/models/v_*.mdl). Nothing is bundled.
//
// Skinning and lighting are done on the CPU and the result is drawn straight
// through the game's Direct3D 8 device in view space, with our own projection
// and a squeezed depth range (like GoldSrc's viewmodel depth hack) so the gun
// never clips into walls. All device state we touch is saved and restored.
#include "common.h"
#include "d3d8.h"
#include <unordered_map>
#include <vector>
#include <stdio.h>

// ------------------------------------------------------------------ file layout (studio.h, v10)
#pragma pack(push, 1)
struct MdlHeader
{
	char id[4]; int version; char name[64]; int length;
	float eye[3], min[3], max[3], bbmin[3], bbmax[3];
	int flags;
	int numbones, boneindex, numbonecontrollers, bonecontrollerindex, numhitboxes, hitboxindex;
	int numseq, seqindex, numseqgroups, seqgroupindex;
	int numtextures, textureindex, texturedataindex;
	int numskinref, numskinfamilies, skinindex;
	int numbodyparts, bodypartindex, numattachments, attachmentindex;
};
struct MdlBone { char name[32]; int parent, flags, controller[6]; float value[6], scale[6]; };
struct MdlSeq
{
	char label[32]; float fps; int flags, activity, actweight, numevents, eventindex, numframes, numpivots, pivotindex;
	int motiontype, motionbone; float linearmovement[3]; int automoveposindex, automoveangleindex;
	float bbmin[3], bbmax[3]; int numblends, animindex, blendtype[2]; float blendstart[2], blendend[2];
	int blendparent, seqgroup, entrynode, exitnode, nodeflags, nextseq;
};
struct MdlBodypart { char name[64]; int nummodels, base, modelindex; };
struct MdlModel
{
	char name[64]; int type; float radius; int nummesh, meshindex;
	int numverts, vertinfoindex, vertindex, numnorms, norminfoindex, normindex, numgroups, groupindex;
};
struct MdlMesh { int numtris, triindex, skinref, numnorms, normindex; };
struct MdlTexture { char name[64]; int flags, width, height, index; };
struct MdlAttachment { char name[32]; int type, bone; float org[3], vectors[3][3]; };
#pragma pack(pop)
static_assert(sizeof(MdlBone) == 112 && sizeof(MdlSeq) == 176 && sizeof(MdlModel) == 112, "studio layout");

enum { TEX_CHROME = 0x02, TEX_FULLBRIGHT = 0x04, TEX_MASKED = 0x40 };

// ------------------------------------------------------------------ loaded model
struct Corner { uint16_t v, n; float s, t; };
struct Mesh { int tex; std::vector<Corner> tris; };
struct Tex
{
	int flags = 0, w = 0, h = 0, pw = 0, ph = 0;
	std::vector<uint32_t> argb; // pw*ph, resampled to a power of two
	void* d3d = nullptr;
};
struct Seq { std::string name; float fps; int frames; bool loop; int animOfs; };
struct Studio
{
	bool ok = false;
	std::vector<uint8_t> file;
	std::vector<MdlBone> bones;
	std::vector<Seq> seqs;
	std::vector<NJS_VECTOR> verts, norms;
	std::vector<uint8_t> vbone, nbone;
	std::vector<Mesh> meshes;
	std::vector<Tex> texs;
	int attachBone = -1;
	NJS_VECTOR attachOrg{};
	void* device = nullptr; // device the textures were created on
	std::vector<NJS_VECTOR> restVerts, restNorms; // world models: skinned once at frame 0 of sequence 0
};

static std::unordered_map<std::string, Studio> g_models;

template <typename T>
static const T* At(const std::vector<uint8_t>& f, int ofs, int count = 1)
{
	if (ofs < 0 || count < 0 || (size_t)ofs + sizeof(T) * (size_t)count > f.size())
		return nullptr;
	return reinterpret_cast<const T*>(f.data() + ofs);
}

static int NextPow2(int v) { int p = 1; while (p < v && p < 1024) p <<= 1; return p; }

static bool Parse(Studio& m)
{
	const auto& f = m.file;
	const MdlHeader* h = At<MdlHeader>(f, 0);
	if (!h || memcmp(h->id, "IDST", 4) || h->version != 10 || h->numbones <= 0 || h->numbones > 128)
		return false;
	if (h->numseqgroups > 1)
		PrintDebug("[Freeman] %s: external sequence groups are not supported\n", h->name);

	const MdlBone* b = At<MdlBone>(f, h->boneindex, h->numbones);
	if (!b) return false;
	m.bones.assign(b, b + h->numbones);
	for (auto& bone : m.bones)
		if (bone.parent >= (int)m.bones.size()) bone.parent = -1;

	const MdlSeq* s = At<MdlSeq>(f, h->seqindex, h->numseq);
	if (!s) return false;
	for (int i = 0; i < h->numseq; i++)
	{
		Seq q;
		q.name.assign(s[i].label, strnlen(s[i].label, 32));
		q.fps = s[i].fps > 0 ? s[i].fps : 30.0f;
		q.frames = s[i].numframes > 0 ? s[i].numframes : 1;
		q.loop = (s[i].flags & 1) != 0;
		q.animOfs = s[i].seqgroup == 0 ? s[i].animindex : -1;
		if (!At<uint16_t>(f, q.animOfs, 6 * h->numbones)) q.animOfs = -1;
		m.seqs.push_back(q);
	}

	// Textures (8-bit indexed, palette follows the pixels).
	const MdlTexture* t = At<MdlTexture>(f, h->textureindex, h->numtextures);
	if (!t) return false;
	for (int i = 0; i < h->numtextures; i++)
	{
		Tex tx;
		tx.flags = t[i].flags;
		tx.w = t[i].width; tx.h = t[i].height;
		const uint8_t* px = At<uint8_t>(f, t[i].index, tx.w * tx.h + 768);
		if (tx.w <= 0 || tx.h <= 0 || tx.w > 2048 || tx.h > 2048 || !px)
		{
			tx.w = tx.h = tx.pw = tx.ph = 1;
			tx.argb.assign(1, 0xFFFF00FF);
			m.texs.push_back(tx);
			continue;
		}
		const uint8_t* pal = px + tx.w * tx.h;
		tx.pw = NextPow2(tx.w); tx.ph = NextPow2(tx.h);
		tx.argb.resize(tx.pw * tx.ph);
		for (int y = 0; y < tx.ph; y++)
			for (int x = 0; x < tx.pw; x++)
			{
				uint8_t idx = px[(y * tx.h / tx.ph) * tx.w + (x * tx.w / tx.pw)];
				uint32_t a = ((tx.flags & TEX_MASKED) && idx == 255) ? 0 : 0xFF;
				tx.argb[y * tx.pw + x] = (a << 24) | (pal[idx * 3] << 16) | (pal[idx * 3 + 1] << 8) | pal[idx * 3 + 2];
			}
		m.texs.push_back(tx);
	}
	const int16_t* skins = At<int16_t>(f, h->skinindex, h->numskinref);

	// Geometry: first (default) sub-model of every body part.
	const MdlBodypart* bp = At<MdlBodypart>(f, h->bodypartindex, h->numbodyparts);
	if (!bp) return false;
	for (int p = 0; p < h->numbodyparts; p++)
	{
		const MdlModel* mod = At<MdlModel>(f, bp[p].modelindex, 1);
		if (!mod || bp[p].nummodels <= 0) continue;
		const float* v = At<float>(f, mod->vertindex, mod->numverts * 3);
		const float* n = At<float>(f, mod->normindex, mod->numnorms * 3);
		const uint8_t* vb = At<uint8_t>(f, mod->vertinfoindex, mod->numverts);
		const uint8_t* nb = At<uint8_t>(f, mod->norminfoindex, mod->numnorms);
		const MdlMesh* me = At<MdlMesh>(f, mod->meshindex, mod->nummesh);
		if (!v || !n || !vb || !nb || !me) continue;
		int vbase = (int)m.verts.size(), nbase = (int)m.norms.size();
		if (vbase + mod->numverts > 65535 || nbase + mod->numnorms > 65535) continue;
		for (int i = 0; i < mod->numverts; i++)
		{
			m.verts.push_back(V3(v[i * 3], v[i * 3 + 1], v[i * 3 + 2]));
			m.vbone.push_back(vb[i] < m.bones.size() ? vb[i] : 0);
		}
		for (int i = 0; i < mod->numnorms; i++)
		{
			m.norms.push_back(V3(n[i * 3], n[i * 3 + 1], n[i * 3 + 2]));
			m.nbone.push_back(nb[i] < m.bones.size() ? nb[i] : 0);
		}
		for (int k = 0; k < mod->nummesh; k++)
		{
			Mesh mesh;
			int sk = me[k].skinref;
			mesh.tex = (skins && sk >= 0 && sk < h->numskinref) ? skins[sk] : sk;
			if (mesh.tex < 0 || mesh.tex >= (int)m.texs.size()) mesh.tex = 0;
			const Tex& tx = m.texs[mesh.tex];
			// Triangle commands: count (<0 fan, >0 strip), then count * {vert, norm, s, t}.
			int ofs = me[k].triindex;
			for (;;)
			{
				const int16_t* c = At<int16_t>(f, ofs);
				if (!c || *c == 0) break;
				int cnt = *c;
				bool fan = cnt < 0;
				if (fan) cnt = -cnt;
				const int16_t* cmd = At<int16_t>(f, ofs + 2, cnt * 4);
				if (!cmd) break;
				ofs += 2 + cnt * 8;
				auto C = [&](int i) {
					Corner cr;
					cr.v = (uint16_t)(vbase + (cmd[i * 4] >= 0 && cmd[i * 4] < mod->numverts ? cmd[i * 4] : 0));
					cr.n = (uint16_t)(nbase + (cmd[i * 4 + 1] >= 0 && cmd[i * 4 + 1] < mod->numnorms ? cmd[i * 4 + 1] : 0));
					cr.s = cmd[i * 4 + 2] / (float)tx.w;
					cr.t = cmd[i * 4 + 3] / (float)tx.h;
					return cr;
				};
				for (int i = 2; i < cnt; i++)
				{
					if (fan) { mesh.tris.push_back(C(0)); mesh.tris.push_back(C(i - 1)); mesh.tris.push_back(C(i)); }
					else if (i & 1) { mesh.tris.push_back(C(i - 1)); mesh.tris.push_back(C(i - 2)); mesh.tris.push_back(C(i)); }
					else { mesh.tris.push_back(C(i - 2)); mesh.tris.push_back(C(i - 1)); mesh.tris.push_back(C(i)); }
				}
			}
			if (!mesh.tris.empty())
				m.meshes.push_back(std::move(mesh));
		}
	}

	const MdlAttachment* att = At<MdlAttachment>(f, h->attachmentindex, h->numattachments);
	if (att && h->numattachments > 0 && att[0].bone >= 0 && att[0].bone < (int)m.bones.size())
	{
		m.attachBone = att[0].bone;
		m.attachOrg = V3(att[0].org[0], att[0].org[1], att[0].org[2]);
	}
	return !m.meshes.empty();
}

static Studio* Load(const std::string& name)
{
	auto it = g_models.find(name);
	if (it != g_models.end())
		return it->second.ok ? &it->second : nullptr;
	Studio& m = g_models[name];
	std::string path = g_cfg.hlPath + "\\valve\\models\\" + name + ".mdl";
	FILE* fp = fopen(path.c_str(), "rb");
	if (!fp)
	{
		PrintDebug("[Freeman] missing model %s\n", path.c_str());
		return nullptr;
	}
	fseek(fp, 0, SEEK_END);
	long sz = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (sz > 0 && sz < 32 * 1024 * 1024)
	{
		m.file.resize(sz);
		if (fread(m.file.data(), 1, sz, fp) != (size_t)sz) m.file.clear();
	}
	fclose(fp);
	m.ok = !m.file.empty() && Parse(m);
	if (!m.ok)
		PrintDebug("[Freeman] could not read model %s\n", path.c_str());
	return m.ok ? &m : nullptr;
}

// ------------------------------------------------------------------ animation (StudioModelRenderer)
struct Mat34 { float m[3][4]; };
struct Quat { float x, y, z, w; };

static Quat AngleQuat(const float a[3])
{
	float sy = sinf(a[2] * 0.5f), cy = cosf(a[2] * 0.5f);
	float sp = sinf(a[1] * 0.5f), cp = cosf(a[1] * 0.5f);
	float sr = sinf(a[0] * 0.5f), cr = cosf(a[0] * 0.5f);
	return { sr * cp * cy - cr * sp * sy, cr * sp * cy + sr * cp * sy, cr * cp * sy - sr * sp * cy, cr * cp * cy + sr * sp * sy };
}

static Quat Slerp(Quat p, Quat q, float t)
{
	float a = (p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z) + (p.w - q.w) * (p.w - q.w);
	float b = (p.x + q.x) * (p.x + q.x) + (p.y + q.y) * (p.y + q.y) + (p.z + q.z) * (p.z + q.z) + (p.w + q.w) * (p.w + q.w);
	if (a > b) q = { -q.x, -q.y, -q.z, -q.w };
	float c = p.x * q.x + p.y * q.y + p.z * q.z + p.w * q.w;
	float s0, s1;
	if (1.0f + c > 1e-6f)
	{
		if (1.0f - c > 1e-6f)
		{
			float om = acosf(c), so = sinf(om);
			s0 = sinf((1.0f - t) * om) / so;
			s1 = sinf(t * om) / so;
		}
		else { s0 = 1.0f - t; s1 = t; }
		return { s0 * p.x + s1 * q.x, s0 * p.y + s1 * q.y, s0 * p.z + s1 * q.z, s0 * p.w + s1 * q.w };
	}
	Quat r = { -p.y, p.x, -p.w, p.z };
	s0 = sinf((1.0f - t) * 0.5f * kPi);
	s1 = sinf(t * 0.5f * kPi);
	return { s0 * p.x + s1 * r.x, s0 * p.y + s1 * r.y, s0 * p.z + s1 * r.z, s0 * p.w + s1 * r.w };
}

static Mat34 QuatMat(const Quat& q, const float pos[3])
{
	Mat34 r;
	r.m[0][0] = 1 - 2 * q.y * q.y - 2 * q.z * q.z; r.m[1][0] = 2 * q.x * q.y + 2 * q.w * q.z; r.m[2][0] = 2 * q.x * q.z - 2 * q.w * q.y;
	r.m[0][1] = 2 * q.x * q.y - 2 * q.w * q.z; r.m[1][1] = 1 - 2 * q.x * q.x - 2 * q.z * q.z; r.m[2][1] = 2 * q.y * q.z + 2 * q.w * q.x;
	r.m[0][2] = 2 * q.x * q.z + 2 * q.w * q.y; r.m[1][2] = 2 * q.y * q.z - 2 * q.w * q.x; r.m[2][2] = 1 - 2 * q.x * q.x - 2 * q.y * q.y;
	r.m[0][3] = pos[0]; r.m[1][3] = pos[1]; r.m[2][3] = pos[2];
	return r;
}

static Mat34 Concat(const Mat34& a, const Mat34& b)
{
	Mat34 r;
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 4; j++)
			r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + (j == 3 ? a.m[i][3] : 0);
	return r;
}

static NJS_VECTOR XformPt(const Mat34& m, const NJS_VECTOR& v)
{
	return { v.x * m.m[0][0] + v.y * m.m[0][1] + v.z * m.m[0][2] + m.m[0][3],
	         v.x * m.m[1][0] + v.y * m.m[1][1] + v.z * m.m[1][2] + m.m[1][3],
	         v.x * m.m[2][0] + v.y * m.m[2][1] + v.z * m.m[2][2] + m.m[2][3] };
}
static NJS_VECTOR XformDir(const Mat34& m, const NJS_VECTOR& v)
{
	return { v.x * m.m[0][0] + v.y * m.m[0][1] + v.z * m.m[0][2],
	         v.x * m.m[1][0] + v.y * m.m[1][1] + v.z * m.m[1][2],
	         v.x * m.m[2][0] + v.y * m.m[2][1] + v.z * m.m[2][2] };
}

// Reads the two run-length-encoded values bracketing `frame` (CalcBoneQuaternion/Position).
static void AnimValues(const std::vector<uint8_t>& f, int ofs, int frame, float& v1, float& v2)
{
	struct AV { uint8_t valid, total; };
	int k = frame;
	for (int guard = 0; guard < 4096; guard++)
	{
		const AV* a = At<AV>(f, ofs);
		if (!a || a->total == 0) { v1 = v2 = 0; return; }
		if (a->total > k) break;
		k -= a->total;
		ofs += (a->valid + 1) * 2;
	}
	const AV* a = At<AV>(f, ofs);
	if (!a) { v1 = v2 = 0; return; }
	auto Val = [&](int i) { const int16_t* s = At<int16_t>(f, ofs + i * 2); return s ? (float)*s : 0.0f; };
	if (a->valid > k)
	{
		v1 = Val(k + 1);
		v2 = a->valid > k + 1 ? Val(k + 2) : (a->total > k + 1 ? v1 : Val(a->valid + 2));
	}
	else
	{
		v1 = Val(a->valid);
		v2 = a->total > k + 1 ? v1 : Val(a->valid + 2);
	}
}

static void SetupBones(const Studio& m, const Seq& sq, float fr, std::vector<Mat34>& out)
{
	int frame = (int)fr;
	float s = fr - frame;
	out.resize(m.bones.size());
	for (size_t i = 0; i < m.bones.size(); i++)
	{
		const MdlBone& b = m.bones[i];
		int anim = sq.animOfs >= 0 ? sq.animOfs + (int)i * 12 : -1;
		const uint16_t* offs = anim >= 0 ? At<uint16_t>(m.file, anim, 6) : nullptr;
		float pos[3], a1[3], a2[3];
		for (int j = 0; j < 3; j++)
		{
			pos[j] = b.value[j];
			if (offs && offs[j])
			{
				float v1, v2;
				AnimValues(m.file, anim + offs[j], frame, v1, v2);
				pos[j] += (v1 * (1.0f - s) + v2 * s) * b.scale[j];
			}
			a1[j] = a2[j] = b.value[j + 3];
			if (offs && offs[j + 3])
			{
				float v1, v2;
				AnimValues(m.file, anim + offs[j + 3], frame, v1, v2);
				a1[j] += v1 * b.scale[j + 3];
				a2[j] += v2 * b.scale[j + 3];
			}
		}
		Quat q = (a1[0] == a2[0] && a1[1] == a2[1] && a1[2] == a2[2]) ? AngleQuat(a1) : Slerp(AngleQuat(a1), AngleQuat(a2), s);
		Mat34 local = QuatMat(q, pos);
		out[i] = (b.parent >= 0 && b.parent < (int)i) ? Concat(out[b.parent], local) : local;
	}
}

// ------------------------------------------------------------------ playback state
static Studio* g_vm = nullptr;
static std::string g_vmName;
static int g_seq = 0;
static float g_seqTime = 0;
static std::vector<std::string> g_idles;
static bool g_inIdle = false;
static float g_nextIdle = 0;
static float g_clock = 0;

static int FindSeq(const char* name)
{
	if (!g_vm || !name) return -1;
	int found[8], n = 0;
	for (int i = 0; i < (int)g_vm->seqs.size() && n < 8; i++)
		if (!_stricmp(g_vm->seqs[i].name.c_str(), name))
			found[n++] = i;
	return n ? found[rand() % n] : -1; // e.g. the MP5 has three "shoot" sequences
}

static float FrameOf(const Seq& s, float t)
{
	float f = t * s.fps;
	float last = (float)(s.frames - 1);
	if (last <= 0) return 0;
	if (s.loop) return f - floorf(f / last) * last;
	return fminf(f, last - 0.001f > 0 ? last - 0.001f : 0);
}

bool Viewmodel_Set(const char* mdl)
{
	if (!mdl || !g_cfg.viewmodels) { g_vm = nullptr; g_vmName.clear(); return false; }
	if (g_vmName != mdl)
	{
		g_vmName = mdl;
		g_vm = Load(mdl);
		g_seq = 0;
		g_seqTime = 0;
	}
	return g_vm != nullptr;
}

void Viewmodel_SetIdles(const char* list)
{
	g_idles.clear();
	std::string cur;
	for (const char* p = list; p && *p; p++)
	{
		if (*p == ' ') { if (!cur.empty()) g_idles.push_back(cur); cur.clear(); }
		else cur += *p;
	}
	if (!cur.empty()) g_idles.push_back(cur);
}

bool Viewmodel_Play(const char* seq)
{
	int i = FindSeq(seq);
	if (i < 0) return false;
	g_seq = i;
	g_seqTime = 0;
	g_inIdle = false;
	return true;
}

static bool Viewmodel_Finished();

bool Viewmodel_Playing(const char* seq)
{
	return g_vm && g_seq < (int)g_vm->seqs.size() && !_stricmp(g_vm->seqs[g_seq].name.c_str(), seq);
}

void Viewmodel_Idle()
{
	if (!g_idles.empty() && Viewmodel_Play(g_idles[0].c_str()))
	{
		g_inIdle = true;
		g_nextIdle = g_clock + Frand(4.0f, 8.0f);
	}
}

bool Viewmodel_Busy() { return !g_inIdle && !Viewmodel_Finished(); }

static bool Viewmodel_Finished()
{
	if (!g_vm || g_seq >= (int)g_vm->seqs.size()) return true;
	const Seq& s = g_vm->seqs[g_seq];
	return !s.loop && g_seqTime * s.fps >= s.frames - 1;
}

void Viewmodel_Frame(float dt)
{
	g_clock += dt;
	if (!g_vm) return;
	g_seqTime += dt;
	const Seq& s = g_vm->seqs[g_seq];
	float dur = s.frames > 1 ? (s.frames - 1) / s.fps : 0;
	bool done = s.loop ? (g_inIdle && g_seqTime >= dur && g_clock >= g_nextIdle) : g_seqTime >= dur;
	if (!done || g_idles.empty())
		return;
	// HL-style WeaponIdle: settle into the first idle, now and then pick another one (a fidget).
	const char* next = g_idles[0].c_str();
	if (g_inIdle && g_idles.size() > 1 && rand() % 3 == 0)
		next = g_idles[1 + rand() % (g_idles.size() - 1)].c_str();
	bool wasIdle = g_inIdle;
	if (Viewmodel_Play(next) || Viewmodel_Play(g_idles[0].c_str()))
	{
		g_inIdle = true;
		const Seq& n = g_vm->seqs[g_seq];
		float ndur = n.frames > 1 ? (n.frames - 1) / n.fps : 1.0f;
		g_nextIdle = g_clock + ndur + (wasIdle ? Frand(0, 3.0f) : Frand(4.0f, 8.0f));
	}
}

// ------------------------------------------------------------------ drawing
struct Vtx { float x, y, z; uint32_t c; float u, v; };
static const DWORD kFVF = 0x002 | 0x040 | 0x100; // XYZ | DIFFUSE | TEX1

static void* MakeTexture(void* d, const Tex& t)
{
	void* tex = nullptr;
	if (FAILED(VCall<HRESULT>(d, dev::CreateTexture, (UINT)t.pw, (UINT)t.ph, (UINT)1, (DWORD)0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) || !tex)
		return nullptr;
	D3DLOCKED_RECT lr;
	if (SUCCEEDED(VCall<HRESULT>(tex, 16, (UINT)0, &lr, (const RECT*)nullptr, (DWORD)0))) // LockRect
	{
		for (int y = 0; y < t.ph; y++)
			memcpy((uint8_t*)lr.pBits + y * lr.Pitch, &t.argb[y * t.pw], t.pw * 4);
		VCall<HRESULT>(tex, 17, (UINT)0); // UnlockRect
	}
	return tex;
}

static uint32_t Shade(float l)
{
	int v = (int)(fminf(fmaxf(l, 0), 1) * 255.0f);
	return 0xFF000000 | (v << 16) | (v << 8) | v;
}

static D3DMATRIX Identity()
{
	D3DMATRIX m{};
	m._11 = m._22 = m._33 = m._44 = 1;
	return m;
}

// HL model space is x forward, y left, z up; D3D view space is x right, y up, z forward.
static NJS_VECTOR ToView(const NJS_VECTOR& p) { return { -p.y, p.z, p.x }; }

static void* GlowTexture(void* d);

bool Viewmodel_Draw(float bobForward, float bobUp, int muzzleFrames, uint32_t muzzleColor)
{
	void* d = Direct3D_Device;
	if (!g_vm || !d)
		return false;
	Studio& m = *g_vm;
	if (m.device != d)
	{
		// New device (first draw, or the game recreated it): textures belong to the old one.
		for (auto& t : m.texs) t.d3d = nullptr;
		m.device = d;
	}

	static std::vector<Mat34> bones;
	const Seq& sq = m.seqs[g_seq];
	SetupBones(m, sq, FrameOf(sq, g_seqTime), bones);

	SavedState st;
	st.Save(d);

	// Projection: HL "fov 90" is horizontal at 4:3; keep that vertical FOV on wide screens.
	float vfovTan = tanf(g_cfg.viewmodelFov * 0.5f * kPi / 180.0f) * 0.75f;
	float aspect = st.vp.Height ? (float)st.vp.Width / (float)st.vp.Height : 4.0f / 3.0f;
	// Near plane 4 like GoldSrc's: some models park parts right at the eye while
	// they're unused (v_shotgun keeps its spare shell at z -0.4..0.4 except during
	// reload) and rely on that plane to hide them.
	const float zn = 4.0f, zf = 1024.0f;
	D3DMATRIX proj{};
	proj._22 = 1.0f / vfovTan;
	proj._11 = proj._22 / aspect;
	proj._33 = zf / (zf - zn);
	proj._34 = 1.0f;
	proj._43 = -zn * zf / (zf - zn);
	D3DMATRIX id = Identity();
	VCall<HRESULT>(d, dev::SetTransform, D3DTS_WORLD, &id);
	VCall<HRESULT>(d, dev::SetTransform, D3DTS_VIEW, &id);
	VCall<HRESULT>(d, dev::SetTransform, D3DTS_PROJECTION, &proj);
	D3DVIEWPORT8 vp = st.vp;
	vp.MinZ = 0.0f;
	vp.MaxZ = 0.05f; // always in front of the world
	VCall<HRESULT>(d, dev::SetViewport, &vp);

	auto RS = [&](D3DRENDERSTATETYPE s, DWORD v) { VCall<HRESULT>(d, dev::SetRenderState, s, v); };
	auto TS = [&](DWORD stage, D3DTEXTURESTAGESTATETYPE s, DWORD v) { VCall<HRESULT>(d, dev::SetTextureStageState, stage, s, v); };
	RS(D3DRS_ZENABLE, TRUE);
	RS(D3DRS_ZWRITEENABLE, TRUE);
	RS(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	RS(D3DRS_CULLMODE, D3DCULL_NONE);
	RS(D3DRS_LIGHTING, FALSE);
	RS(D3DRS_ALPHABLENDENABLE, FALSE);
	RS(D3DRS_ALPHATESTENABLE, TRUE);
	RS(D3DRS_ALPHAREF, 0x80);
	RS(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
	RS(D3DRS_FOGENABLE, FALSE);
	RS(D3DRS_SPECULARENABLE, FALSE);
	RS(D3DRS_FILLMODE, D3DFILL_SOLID);
	TS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
	TS(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
	TS(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
	TS(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
	TS(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
	TS(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
	TS(0, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
	TS(0, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
	TS(0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
	TS(0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
	TS(0, D3DTSS_MIPFILTER, D3DTEXF_NONE);
	TS(0, D3DTSS_TEXCOORDINDEX, 0);
	TS(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	TS(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	TS(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	VCall<HRESULT>(d, dev::SetVertexShader, kFVF);

	// Skin.
	static std::vector<NJS_VECTOR> pv, nv;
	pv.resize(m.verts.size());
	nv.resize(m.norms.size());
	NJS_VECTOR bob = V3(bobForward, 0, bobUp);
	for (size_t i = 0; i < m.verts.size(); i++)
		pv[i] = ToView(XformPt(bones[m.vbone[i]], m.verts[i]) + bob);
	for (size_t i = 0; i < m.norms.size(); i++)
		nv[i] = ToView(XformDir(bones[m.nbone[i]], m.norms[i]));

	const NJS_VECTOR light = Norm(V3(0.35f, 0.8f, -0.5f)); // toward the light, view space
	static std::vector<Vtx> buf;
	for (auto& mesh : m.meshes)
	{
		Tex& t = m.texs[mesh.tex];
		if (!t.d3d) t.d3d = MakeTexture(d, t);
		VCall<HRESULT>(d, dev::SetTexture, (DWORD)0, t.d3d);
		bool chrome = (t.flags & TEX_CHROME) != 0;
		bool full = (t.flags & TEX_FULLBRIGHT) != 0;
		buf.resize(mesh.tris.size());
		for (size_t i = 0; i < mesh.tris.size(); i++)
		{
			const Corner& c = mesh.tris[i];
			const NJS_VECTOR& p = pv[c.v];
			const NJS_VECTOR& n = nv[c.n];
			float l = full ? 1.0f : 0.55f + 0.5f * Dot(n, light);
			Vtx& v = buf[i];
			v.x = p.x; v.y = p.y; v.z = p.z;
			v.c = Shade(l);
			if (chrome)
			{
				// Approximation of GoldSrc chrome: map the view-space normal onto the texture.
				NJS_VECTOR r = Norm(n);
				v.u = r.x * 0.5f + 0.5f;
				v.v = -r.y * 0.5f + 0.5f;
			}
			else { v.u = c.s; v.v = c.t; }
		}
		VCall<HRESULT>(d, dev::DrawPrimitiveUP, D3DPT_TRIANGLELIST, (UINT)(buf.size() / 3), (const void*)buf.data(), (UINT)sizeof(Vtx));
	}

	// Muzzle flash at attachment 0 (HL draws a sprite there from a model event).
	if (muzzleFrames > 0 && m.attachBone >= 0)
	{
		NJS_VECTOR c = ToView(XformPt(bones[m.attachBone], m.attachOrg) + bob);
		VCall<HRESULT>(d, dev::SetTexture, (DWORD)0, GlowTexture(d)); // solid white middle (see GlowTexture)
		RS(D3DRS_ALPHATESTENABLE, FALSE);
		RS(D3DRS_ALPHABLENDENABLE, TRUE);
		RS(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		RS(D3DRS_DESTBLEND, D3DBLEND_ONE);
		RS(D3DRS_ZWRITEENABLE, FALSE);
		// A spiky star: each petal is two triangles (centre, inner ring, outer tip).
		const int n = 7;
		Vtx fan[n * 6];
		float s = Frand(2.0f, 3.2f), rot = Frand(0, 2 * kPi);
		uint32_t tipCol = muzzleColor & 0x00FFFFFF;
		for (int i = 0; i < n; i++)
		{
			float a0 = rot + i * 2 * kPi / n, a1 = rot + (i + 0.5f) * 2 * kPi / n, a2 = rot + (i + 1) * 2 * kPi / n;
			float r0 = s * 0.35f, r1 = s;
			Vtx ctr = { c.x, c.y, c.z, 0xFFFFFFE0, 0.5f, 0.5f };
			Vtx in0 = { c.x + cosf(a0) * r0, c.y + sinf(a0) * r0, c.z, muzzleColor, 0.5f, 0.5f };
			Vtx tip = { c.x + cosf(a1) * r1, c.y + sinf(a1) * r1, c.z, tipCol, 0.5f, 0.5f };
			Vtx in1 = { c.x + cosf(a2) * r0, c.y + sinf(a2) * r0, c.z, muzzleColor, 0.5f, 0.5f };
			fan[i * 6 + 0] = ctr; fan[i * 6 + 1] = in0; fan[i * 6 + 2] = tip;
			fan[i * 6 + 3] = ctr; fan[i * 6 + 4] = tip; fan[i * 6 + 5] = in1;
		}
		VCall<HRESULT>(d, dev::DrawPrimitiveUP, D3DPT_TRIANGLELIST, (UINT)(n * 2), (const void*)fan, (UINT)sizeof(Vtx));
	}

	st.Restore(d);
	return true;
}

// ------------------------------------------------------------------ world-space drawing
// Ninja's njDrawTriangle3D draws nothing when called from the player's display task,
// so projectiles, thick beams and glows go straight to the device too, but in world
// space. The game hands Ninja's current matrix to D3D as VIEW (sonic.exe 0x7912AA) and
// builds WORLD as current * inverse(view) (0x791A50); from a display function the
// current matrix is the camera, so Fx_Capture records it (with the game's projection
// and viewport) and Fx_Flush uses it as VIEW with an identity WORLD.
// Flushing happens at the end of the scene, not in the player's display task: the game
// draws more of the world after the player, and that painted over anything that didn't
// write depth (the blended effects), while the models survived. At scene end the depth
// buffer still holds the whole world, so walls hide our draws like the game's own objects.
struct FxModel { Studio* m; NJS_VECTOR pos, fwd, left, up; float scale; };
static std::vector<FxModel> g_fxModels;
static std::vector<Vtx> g_fxOpaque, g_fxAlpha, g_fxAdd;
static bool g_fxHaveCam = false;
static D3DMATRIX g_fxView, g_fxProj;
static D3DVIEWPORT8 g_fxVp;

void Fx_Capture()
{
	void* d = Direct3D_Device;
	const float* cam = _nj_current_matrix_ptr_;
	if (!d || !cam)
		return;
	memcpy(&g_fxView, cam, sizeof(g_fxView));
	VCall<HRESULT>(d, dev::GetTransform, D3DTS_PROJECTION, &g_fxProj);
	VCall<HRESULT>(d, dev::GetViewport, &g_fxVp);
	g_fxHaveCam = true;
}
static const NJS_VECTOR kWorldLight = Norm(V3(0.3f, 1.0f, 0.2f)); // toward the light

// Everything is drawn textured: shader-based renderers such as sadx-dc-lighting
// (Lantern Engine) always sample texture 0, so untextured triangles came out blank.
// One generated texture serves all effects: white, with a round alpha falloff. Solid
// shapes sample its middle (u = v = 0.5), soft lines sample a cut across it, sprites the whole disc.
static Tex g_glow;
static void* g_glowDevice = nullptr;

static void* GlowTexture(void* d)
{
	if (g_glow.argb.empty())
	{
		const int n = 64;
		g_glow.w = g_glow.h = g_glow.pw = g_glow.ph = n;
		g_glow.argb.resize(n * n);
		for (int y = 0; y < n; y++)
			for (int x = 0; x < n; x++)
			{
				float dx = (x + 0.5f) / n * 2 - 1, dy = (y + 0.5f) / n * 2 - 1;
				float r = sqrtf(dx * dx + dy * dy);
				float a = r < 0.2f ? 1.0f : fmaxf(0.0f, 1.0f - (r - 0.2f) / 0.8f);
				a = a * a * (3 - 2 * a); // smoothstep
				g_glow.argb[y * n + x] = ((uint32_t)(a * 255.0f) << 24) | 0xFFFFFF;
			}
	}
	if (g_glowDevice != d)
	{
		g_glow.d3d = nullptr;
		g_glowDevice = d;
	}
	if (!g_glow.d3d)
		g_glow.d3d = MakeTexture(d, g_glow);
	return g_glow.d3d;
}

static void Push(std::vector<Vtx>& b, const NJS_VECTOR& p, uint32_t c, float u = 0.5f, float v = 0.5f) { b.push_back({ p.x, p.y, p.z, c, u, v }); }
static std::vector<Vtx>& Bucket(uint32_t argb, bool additive)
{
	return additive ? g_fxAdd : (argb >> 24) < 0xFF ? g_fxAlpha : g_fxOpaque;
}

void Fx_Tri(const NJS_VECTOR& a, const NJS_VECTOR& b, const NJS_VECTOR& c, uint32_t argb, bool additive)
{
	auto& B = Bucket(argb, additive);
	Push(B, a, argb); Push(B, b, argb); Push(B, c, argb);
}

void Fx_Line(const NJS_VECTOR& a, const NJS_VECTOR& b, float width, uint32_t argb, bool additive, bool soft)
{
	// Camera-facing ribbon; the side vector is taken per end so long beams that
	// start next to the eye stay flat to the view along their whole length.
	NJS_VECTOR d = b - a;
	NJS_VECTOR sa = Cross(d, g_view.eye - a), sb = Cross(d, g_view.eye - b);
	float la = Len(sa), lb = Len(sb);
	if (la < 1e-6f || lb < 1e-6f)
		return;
	sa = sa * (width * 0.5f / la);
	sb = sb * (width * 0.5f / lb);
	auto& Q = soft && !additive ? g_fxAlpha : Bucket(argb, additive);
	// Soft edges: v runs across the glow texture, so the colour fades out toward both sides.
	float v0 = soft ? 0.0f : 0.5f, v1 = soft ? 1.0f : 0.5f;
	Push(Q, a - sa, argb, 0.5f, v0); Push(Q, a + sa, argb, 0.5f, v1); Push(Q, b + sb, argb, 0.5f, v1);
	Push(Q, a - sa, argb, 0.5f, v0); Push(Q, b + sb, argb, 0.5f, v1); Push(Q, b - sb, argb, 0.5f, v0);
}

void Fx_Sprite(const NJS_VECTOR& at, float radius, uint32_t argb, bool additive)
{
	// Soft round glow facing the camera.
	auto& B = additive ? g_fxAdd : g_fxAlpha;
	NJS_VECTOR r = g_view.right * radius, u = g_view.up * radius;
	Push(B, at - r - u, argb, 0, 1); Push(B, at + r - u, argb, 1, 1); Push(B, at + r + u, argb, 1, 0);
	Push(B, at - r - u, argb, 0, 1); Push(B, at + r + u, argb, 1, 0); Push(B, at - r + u, argb, 0, 0);
}

static uint32_t ShadeColor(uint32_t argb, float l)
{
	l = fminf(fmaxf(l, 0), 1);
	uint32_t r = (uint32_t)(((argb >> 16) & 0xFF) * l), g = (uint32_t)(((argb >> 8) & 0xFF) * l), b = (uint32_t)((argb & 0xFF) * l);
	return (argb & 0xFF000000) | (r << 16) | (g << 8) | b;
}

void Fx_Sphere(const NJS_VECTOR& at, float radius, uint32_t argb)
{
	const int slices = 10, stacks = 6;
	auto& B = Bucket(argb, false);
	auto P = [&](int i, int j, NJS_VECTOR& n) {
		float th = j * kPi / stacks, ph = i * 2 * kPi / slices;
		n = V3(sinf(th) * cosf(ph), cosf(th), sinf(th) * sinf(ph));
		return at + n * radius;
	};
	for (int j = 0; j < stacks; j++)
		for (int i = 0; i < slices; i++)
		{
			NJS_VECTOR n[4], p[4];
			p[0] = P(i, j, n[0]); p[1] = P(i + 1, j, n[1]); p[2] = P(i + 1, j + 1, n[2]); p[3] = P(i, j + 1, n[3]);
			uint32_t c[4];
			for (int k = 0; k < 4; k++) c[k] = ShadeColor(argb, 0.55f + 0.45f * Dot(n[k], kWorldLight));
			Push(B, p[0], c[0]); Push(B, p[1], c[1]); Push(B, p[2], c[2]);
			Push(B, p[0], c[0]); Push(B, p[2], c[2]); Push(B, p[3], c[3]);
		}
}

bool Fx_Model(const char* mdl, const NJS_VECTOR& pos, const NJS_VECTOR& fwd, const NJS_VECTOR& up, float scale)
{
	Studio* m = Load(mdl);
	if (!m)
		return false;
	if (m->restVerts.empty())
	{
		// Projectiles don't animate: skin once at the first frame of the first sequence.
		std::vector<Mat34> bones;
		if (!m->seqs.empty())
			SetupBones(*m, m->seqs[0], 0, bones);
		else
		{
			Mat34 id{};
			id.m[0][0] = id.m[1][1] = id.m[2][2] = 1;
			bones.assign(m->bones.size(), id);
		}
		m->restVerts.resize(m->verts.size());
		m->restNorms.resize(m->norms.size());
		for (size_t i = 0; i < m->verts.size(); i++) m->restVerts[i] = XformPt(bones[m->vbone[i]], m->verts[i]);
		for (size_t i = 0; i < m->norms.size(); i++) m->restNorms[i] = Norm(XformDir(bones[m->nbone[i]], m->norms[i]));
	}
	// HL model space is x forward, y left, z up.
	g_fxModels.push_back({ m, pos, fwd, Cross(up, fwd), up, scale });
	return true;
}

static void DrawBuf(void* d, const std::vector<Vtx>& b)
{
	const size_t kChunk = 3 * 10000;
	for (size_t i = 0; i + 3 <= b.size(); i += kChunk)
	{
		size_t n = b.size() - i < kChunk ? b.size() - i : kChunk;
		VCall<HRESULT>(d, dev::DrawPrimitiveUP, D3DPT_TRIANGLELIST, (UINT)(n / 3), (const void*)(b.data() + i), (UINT)sizeof(Vtx));
	}
}

void Fx_Flush()
{
	void* d = Direct3D_Device;
	bool any = !g_fxModels.empty() || !g_fxOpaque.empty() || !g_fxAlpha.empty() || !g_fxAdd.empty();
	if (d && g_fxHaveCam && any)
	{
		SavedState st;
		st.Save(d);
		D3DMATRIX id = Identity();
		VCall<HRESULT>(d, dev::SetTransform, D3DTS_WORLD, &id);
		VCall<HRESULT>(d, dev::SetTransform, D3DTS_VIEW, &g_fxView);
		VCall<HRESULT>(d, dev::SetTransform, D3DTS_PROJECTION, &g_fxProj);
		VCall<HRESULT>(d, dev::SetViewport, &g_fxVp);

		auto RS = [&](D3DRENDERSTATETYPE s, DWORD v) { VCall<HRESULT>(d, dev::SetRenderState, s, v); };
		auto TS = [&](DWORD stage, D3DTEXTURESTAGESTATETYPE s, DWORD v) { VCall<HRESULT>(d, dev::SetTextureStageState, stage, s, v); };
		RS(D3DRS_ZENABLE, TRUE);
		RS(D3DRS_ZWRITEENABLE, TRUE);
		RS(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
		RS(D3DRS_CULLMODE, D3DCULL_NONE);
		RS(D3DRS_LIGHTING, FALSE);
		RS(D3DRS_ALPHABLENDENABLE, FALSE);
		RS(D3DRS_ALPHATESTENABLE, TRUE);
		RS(D3DRS_ALPHAREF, 0x80);
		RS(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
		RS(D3DRS_FOGENABLE, FALSE);
		RS(D3DRS_SPECULARENABLE, FALSE);
		RS(D3DRS_FILLMODE, D3DFILL_SOLID);
		TS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		TS(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
		TS(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
		TS(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
		TS(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
		TS(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
		TS(0, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
		TS(0, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
		TS(0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
		TS(0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
		TS(0, D3DTSS_MIPFILTER, D3DTEXF_NONE);
		TS(0, D3DTSS_TEXCOORDINDEX, 0);
		TS(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
		TS(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		TS(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
		VCall<HRESULT>(d, dev::SetVertexShader, kFVF);

		// Textured studio models (opaque).
		static std::vector<Vtx> buf;
		for (const FxModel& fm : g_fxModels)
		{
			Studio& m = *fm.m;
			if (m.device != d)
			{
				for (auto& t : m.texs) t.d3d = nullptr;
				m.device = d;
			}
			for (auto& mesh : m.meshes)
			{
				Tex& t = m.texs[mesh.tex];
				if (!t.d3d) t.d3d = MakeTexture(d, t);
				VCall<HRESULT>(d, dev::SetTexture, (DWORD)0, t.d3d);
				bool full = (t.flags & TEX_FULLBRIGHT) != 0;
				bool chrome = (t.flags & TEX_CHROME) != 0;
				buf.resize(mesh.tris.size());
				for (size_t i = 0; i < mesh.tris.size(); i++)
				{
					const Corner& c = mesh.tris[i];
					const NJS_VECTOR& v = m.restVerts[c.v];
					const NJS_VECTOR& nm = m.restNorms[c.n];
					NJS_VECTOR p = fm.pos + (fm.fwd * v.x + fm.left * v.y + fm.up * v.z) * fm.scale;
					NJS_VECTOR n = fm.fwd * nm.x + fm.left * nm.y + fm.up * nm.z;
					Vtx& o = buf[i];
					o.x = p.x; o.y = p.y; o.z = p.z;
					o.c = Shade(full ? 1.0f : 0.5f + 0.5f * Dot(n, kWorldLight));
					if (chrome) { o.u = n.x * 0.5f + 0.5f; o.v = -n.y * 0.5f + 0.5f; }
					else { o.u = c.s; o.v = c.t; }
				}
				DrawBuf(d, buf);
			}
		}

		// Effects: vertex colour times the glow texture.
		VCall<HRESULT>(d, dev::SetTexture, (DWORD)0, GlowTexture(d));
		TS(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		TS(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
		TS(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
		TS(0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
		RS(D3DRS_ALPHATESTENABLE, FALSE);
		DrawBuf(d, g_fxOpaque);
		RS(D3DRS_ZWRITEENABLE, FALSE);
		RS(D3DRS_ALPHABLENDENABLE, TRUE);
		RS(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		RS(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		DrawBuf(d, g_fxAlpha);
		RS(D3DRS_DESTBLEND, D3DBLEND_ONE);
		DrawBuf(d, g_fxAdd);

		st.Restore(d);
	}
	g_fxHaveCam = false;
	g_fxModels.clear();
	g_fxOpaque.clear();
	g_fxAlpha.clear();
	g_fxAdd.clear();
}
