// World queries: geometry traces, shootable targets, damage application.
#include "common.h"
#include <unordered_map>
#include <vector>

// CCL list ids (colliwk::id), found by disassembling CCL_IsHitPlayer/CCL_IsHitBullet:
// 0 = player, 1 = bullet (projectiles that hurt enemies), 2/3 = enemies and breakables, 4 = scenery.
static constexpr int kCclBullet = 1;

// Copied from Gamma's own missile hit sphere (sonic.exe 0x91BA7C): enemies already
// accept damage from this kind of collision, so reusing it lets the game run its
// normal death/explosion/score/time-bonus logic.
static CCL_INFO g_bulletInfo = { 0, CI_FORM_SPHERE, (char)0xF0, 0x4E, 0x400, { 0, 0, 0 }, 5.0f, 0, 0, 0, 0, 0, 0 };

float Frand(float lo, float hi) { return lo + (hi - lo) * (float)rand() / (float)RAND_MAX; }

// ------------------------------------------------------------------ geometry trace
int g_traceCalls = 0;

// Bullets are traced as real rays against the triangles of the stage's collision meshes.
// The game's own mover (MSetPosition) can't do this: it only searches a triangle cache
// built around the player (0x3C48550: 256 meshes, 16384 triangles), so anything
// outside it is missing and shots go straight through.
// Two sources, as in 0x43AEF0: the landtable's COLs, and "dynamic" collision that objects
// register (bridges, lifts, doors; count short 0x3B2D510, entries at 0x3B32D30).
static constexpr Uint32 kPassFlag = 0x400000; // the camera's collision ignores this one and water
static bool g_traceVisibleOnly = false;       // debug: also pass through invisible landtable COLs

struct Tri { NJS_VECTOR a, e1, e2, n; };
struct CollMesh
{
	Uint32 snap[11] = {}; // the object's model, position, angle, scale and child when built
	NJS_VECTOR lo, hi;
	std::vector<Tri> tris;
};

// Debug: what the last hit trace stopped at.
struct Blocker { bool valid; Uint32 flags; void* obj; task* owner; uintptr_t exec; int col; };
static Blocker g_blocker;

static void AddTri(CollMesh& m, const NJS_VECTOR& a, const NJS_VECTOR& b, const NJS_VECTOR& c)
{
	Tri t{ a, b - a, c - a, { 0, 0, 0 } };
	t.n = Norm(Cross(t.e1, t.e2));
	if (Dot(t.n, t.n) < 0.5f)
		return; // degenerate
	for (const NJS_VECTOR* v : { &a, &b, &c })
	{
		m.lo = { fminf(m.lo.x, v->x), fminf(m.lo.y, v->y), fminf(m.lo.z, v->z) };
		m.hi = { fmaxf(m.hi.x, v->x), fmaxf(m.hi.y, v->y), fmaxf(m.hi.z, v->z) };
	}
	m.tris.push_back(t);
}

static void ApplyObject(NJS_OBJECT* o, float* m)
{
	// Same order as the game's collision builder (0x451A00).
	njTranslateV(m, (NJS_VECTOR*)o->pos);
	if (o->ang[2]) njRotateZ(m, (Uint16)o->ang[2]);
	if (o->ang[1]) njRotateY(m, (Uint16)o->ang[1]);
	if (o->ang[0]) njRotateX(m, (Uint16)o->ang[0]);
	njScaleV(m, (NJS_VECTOR*)o->scl);
}

static void AddObject(CollMesh& out, NJS_OBJECT* o, const float* parent, int depth)
{
	float m[16];
	memcpy(m, parent, sizeof(m));
	ApplyObject(o, m);
	NJS_MODEL_SADX* mdl = (NJS_MODEL_SADX*)o->model;
	if (mdl && mdl->points && mdl->meshsets)
	{
		for (int s = 0; s < mdl->nbMeshset; s++)
		{
			const NJS_MESHSET_SADX& ms = mdl->meshsets[s];
			const Sint16* idx = ms.meshes;
			int type = ms.type_matId & NJD_MESHSET_MASK;
			for (int k = 0; idx && k < ms.nbMesh; k++)
			{
				// Quads are stored in strip order, so every type is a strip of n points.
				int n = type == NJD_MESHSET_3 ? 3 : type == NJD_MESHSET_4 ? 4 : (*idx++ & 0x7FFF);
				NJS_VECTOR v[3];
				for (int i = 0; i < n; i++)
				{
					v[0] = v[1];
					v[1] = v[2];
					njCalcPoint(m, &mdl->points[(Uint16)*idx++], &v[2]);
					if (i >= 2)
						AddTri(out, v[0], v[1], v[2]);
				}
			}
		}
	}
	if (depth < 16)
		for (NJS_OBJECT* c = o->child; c; c = c->sibling)
			AddObject(out, c, m, depth + 1);
}

static const float kIdentity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

static bool BuildMesh(CollMesh& m, NJS_OBJECT* o)
{
	m.tris.clear();
	m.lo = { 1e9f, 1e9f, 1e9f };
	m.hi = { -1e9f, -1e9f, -1e9f };
	__try
	{
		memcpy(m.snap, (Uint32*)o + 1, sizeof(m.snap));
		AddObject(m, o, kIdentity, 0);
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		m.tris.clear();
		return false;
	}
}

struct Ray
{
	NJS_VECTOR o, d;
	float radius;
	float best;        // distance to the nearest stop so far
	NJS_VECTOR normal; // of the surface there
};

static bool RayMesh(Ray& r, const CollMesh& m)
{
	// Box test against the part of the ray that could still improve the result.
	float pad = r.radius * 4.0f + 0.1f;
	float t0 = 0, t1 = r.best + pad;
	const float *o = &r.o.x, *d = &r.d.x, *lo = &m.lo.x, *hi = &m.hi.x;
	for (int i = 0; i < 3; i++)
	{
		if (fabsf(d[i]) < 1e-7f)
		{
			if (o[i] < lo[i] - pad || o[i] > hi[i] + pad) return false;
			continue;
		}
		float a = (lo[i] - pad - o[i]) / d[i], b = (hi[i] + pad - o[i]) / d[i];
		t0 = fmaxf(t0, fminf(a, b));
		t1 = fminf(t1, fmaxf(a, b));
		if (t0 > t1) return false;
	}
	bool any = false;
	for (const Tri& tri : m.tris)
	{
		float dn = Dot(r.d, tri.n);
		if (fabsf(dn) < 1e-5f)
			continue;
		NJS_VECTOR ao = r.o - tri.a;
		float t = -Dot(ao, tri.n) / dn;
		if (t < 0)
			continue;
		// Stop with the centre one radius off the surface (less at very shallow angles).
		float stop = fmaxf(0.0f, t - fminf(r.radius / fabsf(dn), r.radius * 4.0f));
		if (stop >= r.best)
			continue;
		NJS_VECTOR p = ao + r.d * t; // barycentric test, with a little slack so seams don't leak
		float e11 = Dot(tri.e1, tri.e1), e12 = Dot(tri.e1, tri.e2), e22 = Dot(tri.e2, tri.e2);
		float p1 = Dot(p, tri.e1), p2 = Dot(p, tri.e2);
		float det = e11 * e22 - e12 * e12;
		if (det <= 0)
			continue;
		float u = (e22 * p1 - e12 * p2) / det, v = (e11 * p2 - e12 * p1) / det;
		if (u < -0.002f || v < -0.002f || u + v > 1.002f)
			continue;
		r.best = stop;
		r.normal = dn < 0 ? tri.n : tri.n * -1.0f;
		any = true;
	}
	return any;
}

static std::vector<CollMesh> g_landMeshes; // by COL index, built when first needed

static void TraceLand(Ray& r)
{
	_OBJ_LANDTABLE* lt = *(_OBJ_LANDTABLE**)0x3B2F718;
	static _OBJ_LANDENTRY* lastEntries = nullptr;
	static int lastCount = 0, lastStage = -1;
	int stage = (int)CurrentLevel << 8 | (int)CurrentAct;
	int count = lt && lt->pLandEntry ? lt->ssCount : 0;
	_OBJ_LANDENTRY* entries = count > 0 ? lt->pLandEntry : nullptr;
	if (entries != lastEntries || count != lastCount || stage != lastStage)
	{
		lastEntries = entries;
		lastCount = count;
		lastStage = stage;
		g_landMeshes.clear();
		g_landMeshes.resize(entries ? count : 0);
	}
	for (int i = 0; entries && i < count; i++)
	{
		const _OBJ_LANDENTRY& e = entries[i];
		Uint32 f = (Uint32)e.slAttribute;
		if (!(f & ColFlags_Solid) || !e.pObject || (g_traceVisibleOnly && !(f & ColFlags_Visible)))
			continue;
		CollMesh& m = g_landMeshes[i];
		if (memcmp(m.snap, (Uint32*)e.pObject + 1, sizeof(m.snap)) != 0) // new, or it moved
			BuildMesh(m, e.pObject);
		if (RayMesh(r, m))
			g_blocker = { true, f, e.pObject, nullptr, 0, i };
	}
}

static bool DynamicActive(const _OBJ_LANDCOLL& e, const Ray& r, uintptr_t* exec)
{
	__try
	{
		if (!e.pObject || !e.pTask || !e.pTask->twp || !(e.pTask->twp->flag & 0x100))
			return false; // the owner has its collision switched off
		*exec = (uintptr_t)e.pTask->exec;
		NJS_MODEL_SADX* mdl = (NJS_MODEL_SADX*)e.pObject->model;
		if (e.pObject->child || !mdl)
			return true;
		// Cheap reject by the model's sphere, with room for models that bend (rope bridges).
		float m[16];
		memcpy(m, kIdentity, sizeof(m));
		ApplyObject(e.pObject, m);
		NJS_VECTOR c;
		njCalcPoint(m, &mdl->center, &c);
		const float* s = e.pObject->scl;
		float rad = mdl->r * fmaxf(fabsf(s[0]), fmaxf(fabsf(s[1]), fabsf(s[2]))) * 1.5f + 20.0f;
		float t = fmaxf(0.0f, fminf(Dot(c - r.o, r.d), r.best));
		return Len(r.o + r.d * t - c) <= rad;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return false;
	}
}

static void TraceDynamic(Ray& r)
{
	int count = *(Sint16*)0x3B2D510;
	if (count > 256) count = 256;
	const _OBJ_LANDCOLL* entries = (const _OBJ_LANDCOLL*)0x3B32D30;
	static CollMesh m; // rebuilt every time: these move, and some bend their vertices
	for (int i = 0; i < count; i++)
	{
		Uint32 f = (Uint32)entries[i].slAttribute;
		// Many solid objects (rope bridges, platforms) register without the Solid flag, so
		// only leave out what is marked as water or pass-through.
		if (!(f & ColFlags_Solid) && (f & (ColFlags_Water | kPassFlag)))
			continue;
		uintptr_t exec = 0;
		if (!DynamicActive(entries[i], r, &exec) || !BuildMesh(m, entries[i].pObject))
			continue;
		if (RayMesh(r, m))
			g_blocker = { true, f, entries[i].pObject, entries[i].pTask, exec, -1 };
	}
}

TraceResult TraceWorld(const NJS_VECTOR& start, const NJS_VECTOR& end, float radius)
{
	g_traceCalls++;
	g_blocker.valid = false;
	TraceResult res{ false, end, { 0, 1, 0 }, 1.0f };
	NJS_VECTOR d = end - start;
	float len = Len(d);
	if (len < 1e-4f)
	{
		res.end = start;
		return res;
	}
	Ray r{ start, d * (1.0f / len), radius, len, { 0, 1, 0 } };
	TraceLand(r);
	TraceDynamic(r);
	if (g_blocker.valid)
	{
		res.hit = true;
		res.end = start + r.d * r.best;
		res.normal = r.normal;
		res.frac = r.best / len;
	}
	return res;
}

// ------------------------------------------------------------------ targets
// Some tasks reuse the taskwk slot for other data, so twp->cwp can be garbage
// (crashed in v0.1 when robots spawned helpers on noticing the player). Only
// trust collision blocks whose back-pointer (set by CCL_Init) is this task, and
// guard the reads with SEH so one odd object can't take the game down.
// Which objects bullets can hit. Enemies, item boxes and bosses use collision ids 2 and 3,
// the same two lists Gamma's own lock-on searches (0x4C4850). Id 4 is general scenery
// (checkpoints, posts, doors, lifts, fire): a post pair's 30-unit-tall boxes became a
// 30-radius ball that filled the gap between them, i.e. an invisible wall. Only id-4
// objects whose own code breaks them when hit are let through, by their exec.
static bool ShootableId(const colliwk* cwp, const task* t)
{
	if (cwp->id == 2 || cwp->id == 3)
		return true;
	if (cwp->id != 4)
		return false;
	switch ((uintptr_t)t->exec)
	{
	case 0x4E2610: // OBrocu (id 4 when playing as Gamma; calls EnemyCheckDamage)
	case 0x5A96D0: // OKowaresuisou (Final Egg breakable tank)
	case 0x5B23B0: // ODrum (Final Egg)
		return true;
	}
	return false;
}

static bool EvalTarget(task* t, Target* out)
{
	__try
	{
		taskwk* twp = t->twp;
		if (!twp || !t->exec)
			return false;
		colliwk* cwp = twp->cwp;
		if (!cwp || cwp->mytask != t || !cwp->info || cwp->nbInfo == 0 || cwp->nbInfo > 64)
			return false;
		if (!ShootableId(cwp, t))
			return false;
		// Use the biggest collision entry as the hit volume.
		float best = 0;
		NJS_VECTOR c = twp->pos;
		for (int i = 0; i < cwp->nbInfo; i++)
		{
			const CCL_INFO& in = cwp->info[i];
			float rad = in.a;
			NJS_VECTOR cc = twp->pos + in.center;
			if (in.form == CI_FORM_CYLINDER || in.form == CI_FORM_CYLINDER2 || in.form == CI_FORM_CAPSULE)
			{
				rad = fmaxf(in.a, in.b * 0.5f);
				cc.y += in.b * 0.5f;
			}
			else if (in.form == CI_FORM_RECTANGLE || in.form == CI_FORM_RECTANGLE2 || in.form == CI_FORM_RECTANGLE3)
			{
				rad = fmaxf(in.a, fmaxf(in.b, in.c));
			}
			if (rad > best && rad < 200.0f)
			{
				best = rad;
				c = cc;
			}
		}
		if (!(best > 0))
			return false;
		*out = { t, c, best };
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return false;
	}
}

static void CollectFrom(task* t, Target* out, int max, int& n, int depth)
{
	for (; t && n < max; t = t->next)
	{
		if (EvalTarget(t, &out[n]))
			n++;
		if (t->ctp && depth < 4)
			CollectFrom(t->ctp, out, max, n, depth + 1);
	}
}

int CollectTargets(Target* out, int max)
{
	int n = 0;
	for (int i = 0; i < 8; i++)
	{
		task* head = (task*)ObjectListThing[i];
		CollectFrom(head, out, max, n, 0);
	}
	return n;
}

int RayTargets(const Target* t, int n, const NJS_VECTOR& o, const NJS_VECTOR& d, float maxDist, float* outDist)
{
	int best = -1;
	float bestT = maxDist;
	for (int i = 0; i < n; i++)
	{
		NJS_VECTOR oc = o - t[i].center;
		float b = Dot(oc, d);
		float c = Dot(oc, oc) - t[i].radius * t[i].radius;
		float disc = b * b - c;
		if (disc < 0)
			continue;
		float s = sqrtf(disc);
		float hit = -b - s;
		if (hit < 0)
			hit = -b + s; // started inside
		if (hit >= 0 && hit < bestT)
		{
			bestT = hit;
			best = i;
		}
	}
	if (outDist)
		*outDist = bestT;
	return best;
}

// ------------------------------------------------------------------ damage
static std::unordered_map<task*, float> g_hp;
static const float kEnemyHP = 20.0f; // HL1-ish: glock 3 shots, 357 one shot, crowbar 2 hits

struct DamageSphereData
{
	int life;
};

static void __cdecl DamageSphere_Exec(task* tp)
{
	taskwk* twp = tp->twp;
	if (--twp->wtimer == 0 || twp->wtimer > 60)
	{
		FreeTask(tp);
		return;
	}
	EntryColliList(twp);
}

// Lock-on-only targets. Some objects (E-105 Zeta's parts in Hot Shelter, 0x5A40B0) ignore
// plain bullets: they only take a hit from an id-1 bullet whose task twp+0x10 (ang.z) is
// the lock-on marker task stored in their enemywk+0x40, i.e. one of Gamma's homing
// missiles fired at them. Vanilla markers come from GammaTargetThing (0x4C4B28: task with
// exec 0x4CF090 and a 0x34-byte awp) and are released by 0x4CEFE0 (which sets the marker's
// exec to DestroyTask). We give our kills a stand-in marker with the same shape, so every
// kill counts as a locked-on missile hit. Only for collision ids 2/3 with an enemywk and
// info damage & 0xC != 0xC: exactly what Gamma's own lock-on accepts (0x4C4850).
static void __cdecl LockMarker_Exec(task*) {}

static task* LockMarkerFor(task* tp)
{
	__try
	{
		taskwk* twp = tp->twp;
		colliwk* cwp = twp ? twp->cwp : nullptr;
		uint8_t* ewp = (uint8_t*)tp->mwp;
		if (!cwp || cwp->mytask != tp || !cwp->info || !ewp || (cwp->id != 2 && cwp->id != 3))
			return nullptr;
		if ((((uint8_t*)cwp->info)[3] & 0xC) == 0xC)
			return nullptr;
		task*& marker = *(task**)(ewp + 0x40);
		if (marker)
			return marker; // already locked (by an earlier kill attempt)
		task* m = CreateElementalTask(LoadObj_Data1, 5, LockMarker_Exec);
		if (!m || !m->twp)
			return nullptr;
		m->awp = (anywk*)CAlloc(1, 0x34);
		if (!m->awp)
		{
			FreeTask(m);
			return nullptr;
		}
		m->twp->pos = twp->pos;
		marker = m;
		return m;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return nullptr;
	}
}

static void SpawnKillSphere(const NJS_VECTOR& at, float radius, task* lockMarker = nullptr)
{
	task* tp = CreateElementalTask(LoadObj_Data1, 2, DamageSphere_Exec);
	if (!tp || !tp->twp)
		return;
	taskwk* twp = tp->twp;
	twp->pos = at;
	twp->wtimer = 3; // live for a few frames so the collision pass sees it
	twp->ang.z = (int)(intptr_t)lockMarker; // "fired at this lock-on" (see LockMarkerFor)
	static CCL_INFO info;
	info = g_bulletInfo;
	info.a = radius;
	CCL_Init(tp, &info, 1, kCclBullet);
	EntryColliList(twp);
}

// Developer readout (DebugKeys): what the last kill looked like.
struct KillInfo { bool valid; uintptr_t exec; int id; unsigned dmg, attr; void* mwp; void* marker; };
static KillInfo g_lastKill;

void DamageTarget(task* tp, const NJS_VECTOR& at, float damage)
{
	if (!tp || !tp->twp)
		return;
	auto it = g_hp.find(tp);
	float hp = it == g_hp.end() ? kEnemyHP : it->second;
	hp -= damage;
	if (hp <= 0)
	{
		g_hp.erase(tp);
		task* marker = LockMarkerFor(tp);
		__try
		{
			colliwk* cwp = tp->twp->cwp;
			g_lastKill = { true, (uintptr_t)tp->exec, cwp ? cwp->id : -1, cwp && cwp->info ? ((uint8_t*)cwp->info)[3] : 0u,
				cwp && cwp->info ? cwp->info->attr : 0u, tp->mwp, marker };
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {}
		SpawnKillSphere(tp->twp->pos, 30.0f, marker);
		SpawnKillSphere(at, 8.0f, marker);
	}
	else
	{
		g_hp[tp] = hp;
	}
}

void RadiusDamage(const NJS_VECTOR& at, float radiusHL, float damage, bool hurtPlayer)
{
	float rad = radiusHL * kHL;
	static Target targets[256];
	int n = CollectTargets(targets, 256);
	for (int i = 0; i < n; i++)
	{
		float d = Len(targets[i].center - at) - targets[i].radius;
		if (d < 0)
			d = 0;
		if (d < rad)
		{
			// HL1 RadiusDamage falloff: linear with distance.
			float dmg = damage * (1.0f - d / rad);
			// Explosions can't see through walls in HL1.
			TraceResult tr = TraceWorld(at, targets[i].center, 0.5f);
			if (!tr.hit || Len(tr.end - targets[i].center) < targets[i].radius + 2.0f)
				DamageTarget(targets[i].tp, targets[i].center, dmg);
		}
	}
	// Item boxes etc. that check explosion range on their own will still react
	// to the game-side flash; the player is not hurt (Gamma's life is time-based).
	if (hurtPlayer && playertwp[0] && Len(playertwp[0]->pos - at) < rad * 0.5f)
		AddViewPunch(Frand(-8.0f, 8.0f));
}

void HurtPlayer(float) {}

// ------------------------------------------------------------------ developer readout
// Nearest object with collision along the view ray, whatever its CCL id (so things the
// weapons ignore, like some boss missiles, show up too).
struct Probe { task* tp; float dist; };
static void ProbeFrom(task* t, const NJS_VECTOR& o, const NJS_VECTOR& d, Probe& best, int depth)
{
	for (; t; t = t->next)
	{
		__try
		{
			taskwk* twp = t->twp;
			colliwk* cwp = twp ? twp->cwp : nullptr;
			if (t->exec && cwp && cwp->mytask == t && cwp->info && cwp->nbInfo > 0 && cwp->nbInfo <= 64 && cwp->id > 1 && t != playertp[0])
			{
				float rad = 0;
				for (int i = 0; i < cwp->nbInfo; i++) rad = fmaxf(rad, fmaxf(cwp->info[i].a, cwp->info[i].b));
				rad = fminf(rad, 100.0f) + 2.0f;
				Target tg{ t, twp->pos, rad };
				float hit;
				if (RayTargets(&tg, 1, o, d, best.dist, &hit) == 0)
					best = { t, hit };
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {}
		if (t->ctp && depth < 4)
			ProbeFrom(t->ctp, o, d, best, depth + 1);
	}
}

void World_DebugDraw(int row, uint32_t c)
{
	NJS_VECTOR o = g_view.eye, d = g_view.fwd;
	float range = 2000.0f;
	TraceResult a = TraceWorld(o, o + d * range, 0.2f);
	Blocker bl = g_blocker;
	g_traceVisibleOnly = true;
	TraceResult b = TraceWorld(o, o + d * range, 0.2f);
	g_traceVisibleOnly = false;
	Draw_Text(1, row++, c, "aim: wall at %.0f  (ignoring invisible collision: %.0f)  COLs %d dyn %d",
		a.hit ? Len(a.end - o) : -1.0f, b.hit ? Len(b.end - o) : -1.0f, (int)g_landMeshes.size(), (int)*(Sint16*)0x3B2D510);
	Draw_Text(1, row++, c, "  eye %.0f %.0f %.0f  dir %.2f %.2f %.2f", o.x, o.y, o.z, d.x, d.y, d.z);
	if (a.hit)
	{
		Draw_Text(1, row++, c, "  hit at %.0f %.0f %.0f  normal %.2f %.2f %.2f", a.end.x, a.end.y, a.end.z, a.normal.x, a.normal.y, a.normal.z);
		if (bl.owner)
			Draw_Text(1, row++, c, "  blocker: flags %08X dynamic obj %p exec %06X", bl.flags, bl.obj, (unsigned)bl.exec);
		else
			Draw_Text(1, row++, c, "  blocker: flags %08X landtable COL #%d obj %p", bl.flags, bl.col, bl.obj);
	}
	Probe best{ nullptr, range };
	for (int i = 0; i < 8; i++)
		ProbeFrom((task*)ObjectListThing[i], o, d, best, 0);
	if (best.tp)
	{
		__try
		{
			task* t = best.tp;
			colliwk* cwp = t->twp->cwp;
			uint8_t* ewp = (uint8_t*)t->mwp;
			auto hp = g_hp.find(t);
			Draw_Text(1, row++, c, "aim obj: exec %06X id %u n %d dmg %02X attr %08X dist %.0f %s",
				(unsigned)(uintptr_t)t->exec, cwp->id, (int)cwp->nbInfo, ((uint8_t*)cwp->info)[3], cwp->info->attr, best.dist,
				ShootableId(cwp, t) ? "STOPS BULLETS" : "(ignored)");
			Draw_Text(1, row++, c, "   flag %04X mwp %p lock %p hp %.0f", (unsigned)(uint16_t)t->twp->flag, ewp,
				ewp ? *(void**)(ewp + 0x40) : nullptr, hp != g_hp.end() ? hp->second : kEnemyHP);
		}
		__except (EXCEPTION_EXECUTE_HANDLER) { row += 2; }
	}
	else
		Draw_Text(1, row++, c, "aim obj: none");
	if (g_lastKill.valid)
		Draw_Text(1, row++, c, "last kill: exec %06X id %d dmg %02X attr %08X mwp %p marker %p", (unsigned)g_lastKill.exec,
			g_lastKill.id, g_lastKill.dmg, g_lastKill.attr, g_lastKill.mwp, g_lastKill.marker);
}

// ------------------------------------------------------------------ Gamma's time bonus
// Gamma earns seconds per kill through a destructor the game swaps into each enemy:
// GammaTargetThing (0x4C4A90) calls 0x4C4850 on the CCL entry lists at 0x3B240F8 /
// 0x3B26E48 (counts 0x3B2746C / 0x3B27C88). For every enemy there it keeps the old
// destructor in mwp+0x44 and installs 0x4C47E0, which, when the enemy is freed after
// EnemyCheckDamage flagged a player/bullet hit (mwp+0x4F & 0x10, so our kill spheres
// count), adds time through 0x4A0170 (the "+N" tally, E102_TimeAddHud) and then runs
// the old destructor. That only happens while Gamma's own lock-on is in use, which the
// mod replaces, so a small task of ours makes the same call every frame. It runs in
// task list 6 like GammaTargetThing, after enemies have registered their collision.
static task* g_bonusTask = nullptr;

static void TagEnemiesForTimeBonus(int count, void* list)
{
	static const void* const fn = (void*)0x4C4850; // usercall: eax = count, ecx = colliwk* array
	__asm
	{
		push edx // the callee uses edx; keep it from the compiler's view of the block
		mov eax, [count]
		mov ecx, [list]
		call fn
		pop edx
	}
}

// Combos. E102_TimeAddHud (0x49FF10) tallies kills: each one is worth a second more than
// the last, up to 5 (1, 2, 3, 4, 5, 5, ...), and the total is paid out when the tally
// closes. twp+0xC counts kills still pending (lock-on shots in flight), twp+0xD kills
// to count. The tally stays open while anything is pending and otherwise closes ~15
// frames after its last kill, or after an idle timeout (frame counter awp+8, reset on
// every kill, compared with 300 at 0x49FFAB). Vanilla lock-ons register their targets
// as pending, so a volley adds up; our kills never are, so each paid 1 second. Keeping
// one phantom pending kill in every tally makes a kill streak one combo that lasts
// until you go kComboWindow frames without a kill. When a tally closes, the game also
// pays pending kills as extra combo steps (0x4A00AB), so the phantom is worth one more
// step: a lone kill pays 2 s, a 5-kill streak 1+2+3+4+5 + 5 = 20 s.
static constexpr int kComboWindow = 60 * 8;
static task* g_comboHud = nullptr;

static void KeepComboOpen()
{
	task* hud = *(task**)0x3C56DF8; // E102_TimeAddHud_ptr
	if (!hud || hud == g_comboHud || !hud->twp)
		return;
	int8_t* tw = (int8_t*)hud->twp;
	if (tw[0] > 3) // modes 4+ are paying out
		return;
	tw[0xC]++;
	g_comboHud = hud;
}

static void __cdecl BonusTask_Exec(task*)
{
	if (CurrentCharacter != Characters_Gamma || !FirstPersonActive())
		return;
	TagEnemiesForTimeBonus(*(uint16_t*)0x3B2746C, (void*)0x3B240F8);
	TagEnemiesForTimeBonus(*(uint16_t*)0x3B27C88, (void*)0x3B26E48);
	KeepComboOpen();
}

static void __cdecl BonusTask_Dest(task*) { g_bonusTask = nullptr; } // freed with the level

void World_Frame()
{
	static bool patched = false;
	if (!patched)
	{
		patched = true;
		WriteData((int*)0x49FFAC, kComboWindow); // tally idle timeout (cmp eax, 300 at 0x49FFAB)
	}
	if (!g_bonusTask && GameState == 15 && CurrentCharacter == Characters_Gamma)
	{
		g_bonusTask = CreateElementalTask(0, 6, BonusTask_Exec);
		if (g_bonusTask)
			g_bonusTask->dest = BonusTask_Dest;
	}
}

void World_Reset()
{
	g_hp.clear();
}
