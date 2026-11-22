// World queries: geometry traces, shootable targets, damage application.
#include "common.h"
#include <unordered_map>
#include <vector>

// CCL list ids (colliwk::id), found by disassembling CCL_IsHitPlayer/CCL_IsHitBullet:
// 0 = player, 1 = bullet (projectiles that hurt enemies), 4 = most enemies.
static constexpr int kCclPlayer = 0;
static constexpr int kCclBullet = 1;

// Copied from Gamma's own missile hit sphere (sonic.exe 0x91BA7C): enemies already
// accept damage from this kind of collision, so reusing it lets the game run its
// normal death/explosion/score/time-bonus logic.
static CCL_INFO g_bulletInfo = { 0, CI_FORM_SPHERE, (char)0xF0, 0x4E, 0x400, { 0, 0, 0 }, 5.0f, 0, 0, 0, 0, 0, 0 };

float Frand(float lo, float hi) { return lo + (hi - lo) * (float)rand() / (float)RAND_MAX; }

// ------------------------------------------------------------------ geometry trace
TraceResult TraceWorld(const NJS_VECTOR& start, const NJS_VECTOR& end, float radius)
{
	TraceResult r{ false, end, { 0, 1, 0 }, 1.0f };
	NJS_VECTOR d = end - start;
	float len = Len(d);
	if (len < 1e-4f)
	{
		r.end = start;
		return r;
	}

	// Make sure the geometry along the whole segment is in the collision list.
	NJS_VECTOR mid = (start + end) * 0.5f;
	ListGroundForCollision(mid.x, mid.y, mid.z, len * 0.5f + 20.0f);

	const float step = 3.0f;
	int steps = (int)ceilf(len / step);
	NJS_VECTOR dir = d * (1.0f / len);
	NJS_VECTOR p = start;
	for (int i = 0; i < steps; i++)
	{
		float seg = (i == steps - 1) ? (len - step * i) : step;
		NJS_VECTOR want = dir * seg;
		NJS_POINT3 pp = p;
		NJS_POINT3 vv = want;
		Angle3 a = { 0, 0, 0 };
		if (MSetPosition(&pp, &vv, &a, radius))
		{
			// Movement was clipped: the removed component approximates the surface normal.
			NJS_VECTOR removed = want - vv;
			NJS_VECTOR n = Norm(removed) * -1.0f;
			if (Len(removed) < 1e-4f)
				n = dir * -1.0f;
			r.hit = true;
			r.end = p;
			r.normal = n;
			r.frac = (step * i) / len;
			return r;
		}
		p = p + want;
	}
	return r;
}

// ------------------------------------------------------------------ targets
static void CollectFrom(task* t, Target* out, int max, int& n, int depth)
{
	for (; t && n < max; t = t->next)
	{
		taskwk* twp = t->twp;
		if (twp && twp->cwp && twp->cwp->info && t->exec)
		{
			colliwk* cwp = twp->cwp;
			if (cwp->id != kCclPlayer && cwp->id != kCclBullet)
			{
				// Use the biggest collision entry as the hit volume.
				float best = 0;
				NJS_VECTOR c = twp->pos;
				for (int i = 0; i < cwp->nbInfo; i++)
				{
					CCL_INFO& in = cwp->info[i];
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
				// Only things that look like enemies (list 4) or small/medium breakables.
				if (best > 0 && (cwp->id == 4 || cwp->id == 3 || cwp->id == 2))
				{
					out[n++] = { t, c, best };
				}
			}
		}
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

static void SpawnKillSphere(const NJS_VECTOR& at, float radius)
{
	task* tp = CreateElementalTask(LoadObj_Data1, 2, DamageSphere_Exec);
	if (!tp || !tp->twp)
		return;
	taskwk* twp = tp->twp;
	twp->pos = at;
	twp->wtimer = 3; // live for a few frames so the collision pass sees it
	static CCL_INFO info;
	info = g_bulletInfo;
	info.a = radius;
	CCL_Init(tp, &info, 1, kCclBullet);
	EntryColliList(twp);
}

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
		SpawnKillSphere(tp->twp->pos, 30.0f);
		SpawnKillSphere(at, 8.0f);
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

void World_Frame() {}

void World_Reset()
{
	g_hp.clear();
}
