// World queries: geometry traces, shootable targets, damage application.
#include "common.h"
#include <unordered_map>
#include <vector>

// CCL list ids (colliwk::id), found by disassembling CCL_IsHitPlayer/CCL_IsHitBullet:
// 0 = player, 1 = bullet (projectiles that hurt enemies), 2/3 = enemies and breakables, 4 = scenery.
static constexpr int kCclBullet = 1;

// Copied from Gamma's own missile hit sphere (sonic.exe 0x91BA7C): enemies already
// accept damage from this kind of collision, so reusing it lets the game run its
// normal death/explosion/score/time-bonus logic. The damage byte is 0x4F instead of its 0x4E:
// a hit only counts if attack (bits 0-1) > the target's defence (bits 2-3), and bosses like
// E-103 have defence 2. Attack 3 is what another vanilla id-1 bullet uses (0x98201C). Defence 3
// is the game's "invincible right now", so those moments still work.
static CCL_INFO g_bulletInfo = { 0, CI_FORM_SPHERE, (char)0xF0, 0x4F, 0x400, { 0, 0, 0 }, 5.0f, 0, 0, 0, 0, 0, 0 };

float Frand(float lo, float hi) { return lo + (hi - lo) * (float)rand() / (float)RAND_MAX; }

// ------------------------------------------------------------------ geometry trace
int g_traceCalls = 0;

// ListGroundForCollision fills a list of collision meshes near a point: count (short) at
// 0x3B32724, 12-byte entries at 0x3B2F720 starting with the mesh's ColFlags.
// MSetPositionIgnoreAttribute (0x439620) skips entries whose flags share a bit with its
// mask. We tag entries the trace should pass through with an unused bit for the call,
// then put every entry's flags back.
static constexpr Uint32 kSkipBit = 0x40000000;
static Sint16& ColListCount() { return *(Sint16*)0x3B32724; }
static Uint32& ColListFlags(int i) { return *(Uint32*)(0x3B2F720 + i * 12); }
static bool g_traceVisibleOnly = false; // debug: also pass through invisible collision

// Debug: when set, a hit also records which collision-list entries blocked the step.
struct Blocker { Uint32 flags; void* obj; task* owner; uintptr_t exec; int col; };
static bool g_traceFindBlockers = false;
static Blocker g_blockers[4];
static int g_nBlockers = 0, g_blockerListCount = 0;

// Index of a landtable COL whose model is obj (SALVL shows COLs by this index), or -1.
static int LandColIndex(void* obj)
{
	__try
	{
		uint8_t* lt = *(uint8_t**)0x3B2F718;
		if (!lt || !obj) return -1;
		int n = *(Sint16*)lt;
		uint8_t* cols = *(uint8_t**)(lt + 0xC);
		for (int i = 0; i < n; i++)
			if (*(void**)(cols + i * 0x24 + 0x18) == obj) return i;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {}
	return -1;
}

TraceResult TraceWorld(const NJS_VECTOR& start, const NJS_VECTOR& end, float radius)
{
	g_traceCalls++;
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

	// Bullets pass through collision the player passes through too (non-solid: water,
	// triggers), and in the debug comparison also through invisible collision.
	static Uint32 saved[1024];
	int nCol = ColListCount();
	if (nCol < 0) nCol = 0;
	if (nCol > 1024) nCol = 1024;
	for (int i = 0; i < nCol; i++)
	{
		Uint32& f = ColListFlags(i);
		saved[i] = f;
		bool pass = !(f & ColFlags_Solid) || (g_traceVisibleOnly && !(f & ColFlags_Visible));
		f = pass ? (f | kSkipBit) : (f & ~kSkipBit);
	}
	struct Restore
	{
		int n;
		~Restore() { for (int i = 0; i < n; i++) ColListFlags(i) = saved[i]; }
	} restore{ nCol };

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
		if (MSetPositionIgnoreAttribute(&pp, &vv, &a, kSkipBit, radius))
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
			if (g_traceFindBlockers)
			{
				// Retry the clipped step against one entry at a time.
				g_nBlockers = 0;
				g_blockerListCount = nCol;
				for (int j = 0; j < nCol; j++)
				{
					if (ColListFlags(j) & kSkipBit) continue; // already passed through
					for (int k = 0; k < nCol; k++) ColListFlags(k) |= kSkipBit;
					ColListFlags(j) &= ~kSkipBit;
					NJS_POINT3 p2 = p, v2 = want;
					Angle3 a2 = { 0, 0, 0 };
					bool clip = MSetPositionIgnoreAttribute(&p2, &v2, &a2, kSkipBit, radius);
					for (int k = 0; k < nCol; k++) // back to the tagging used by the trace
						ColListFlags(k) = (saved[k] & ~kSkipBit) | (!(saved[k] & ColFlags_Solid) || (g_traceVisibleOnly && !(saved[k] & ColFlags_Visible)) ? kSkipBit : 0);
					if (clip && g_nBlockers < 4)
					{
						Blocker& b = g_blockers[g_nBlockers++];
						uint8_t* e = (uint8_t*)(0x3B2F720 + j * 12);
						b = { saved[j], *(void**)(e + 4), *(task**)(e + 8), 0, -1 };
						__try { if (b.owner) b.exec = (uintptr_t)b.owner->exec; } __except (EXCEPTION_EXECUTE_HANDLER) {}
						b.col = b.owner ? -1 : LandColIndex(b.obj);
					}
				}
			}
			return r;
		}
		p = p + want;
	}
	return r;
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
		*out = { t, c, best, true };
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return false;
	}
}

// E-105 Zeta (Hot Shelter). Its body (exec 0x5A48E0) is always invincible (defence 3); the
// eight gun pods around it take the damage. The pods are tasks without an exec, so EvalTarget
// can't tell them from dead tasks: read them from the body's own list instead (awp+0x98,
// 0x48 bytes each: +0 state (5 = destroyed), +4 task, +0x28 position, +0x34 inner position).
// The game only gives collision to pods facing the player (test copied from 0x5A41CA).
static constexpr uintptr_t kZetaExec = 0x5A48E0;
static constexpr float kPodRadius = 8.0f;

static bool IsZetaPod(task* tp)
{
	__try
	{
		return !tp->exec && tp->twp && tp->twp->cwp && tp->twp->cwp->mytask == tp;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return false;
	}
}

static void CollectZetaPods(task* body, Target* out, int max, int& n)
{
	__try
	{
		const uint8_t* awp = (const uint8_t*)body->awp;
		if (!awp || !playertwp[0])
			return;
		const NJS_VECTOR toBody = body->twp->pos - playertwp[0]->pos;
		for (int i = 0; i < 8 && n < max; i++)
		{
			const uint8_t* pod = awp + 0x98 + i * 0x48;
			task* tp = *(task* const*)(pod + 4);
			if (*(const int*)pod == 5 || !tp || !IsZetaPod(tp))
				continue;
			const NJS_VECTOR pos = *(const NJS_VECTOR*)(pod + 0x28);
			const NJS_VECTOR out3 = pos - *(const NJS_VECTOR*)(pod + 0x34);
			if (toBody.x * out3.x + toBody.z * out3.z >= 0)
				continue; // on the far side
			out[n++] = { tp, pos, kPodRadius, true };
		}
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void CollectFrom(task* t, Target* out, int max, int& n, int depth)
{
	for (; t && n < max; t = t->next)
	{
		if (EvalTarget(t, &out[n]))
		{
			Target& hit = out[n++];
			if ((uintptr_t)t->exec == kZetaExec)
			{
				hit.lockable = false; // still stops shots
				CollectZetaPods(t, out, max, n);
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

// Lock-on-only targets. Some objects (E-105 Zeta's parts in Hot Shelter, 0x5A40B0) ignore
// plain bullets: they only take a hit from an id-1 bullet whose task twp+0x10 (value) is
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
	// "Fired at this lock-on" (see LockMarkerFor). The game reads it at twp+0x10 (0x4CEFD0).
	static_assert(offsetof(taskwk, value) == 0x10, "taskwk::value must be the field 0x4CEFD0 reads");
	*(task**)&twp->value = lockMarker;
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
		if (IsZetaPod(tp))
			// A pod only looks at the last bullet that touched it, so keep each kill sphere off
			// the neighbouring pods or a volley's hits would cancel each other out.
			SpawnKillSphere(tp->twp->pos, 5.0f, marker);
		else
		{
			SpawnKillSphere(tp->twp->pos, 30.0f, marker);
			SpawnKillSphere(at, 8.0f, marker);
		}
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
				Target tg{ t, twp->pos, rad, true };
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
	g_traceFindBlockers = true;
	g_nBlockers = 0;
	TraceResult a = TraceWorld(o, o + d * range, 0.2f);
	g_traceFindBlockers = false;
	g_traceVisibleOnly = true;
	TraceResult b = TraceWorld(o, o + d * range, 0.2f);
	g_traceVisibleOnly = false;
	Draw_Text(1, row++, c, "aim: wall at %.0f  (ignoring invisible collision: %.0f)",
		a.hit ? Len(a.end - o) : -1.0f, b.hit ? Len(b.end - o) : -1.0f);
	if (a.hit)
	{
		Draw_Text(1, row++, c, "  hit at %.0f %.0f %.0f  normal %.2f %.2f %.2f  list %d (land %d dyn %d)", a.end.x, a.end.y, a.end.z,
			a.normal.x, a.normal.y, a.normal.z, g_blockerListCount, *(int*)0x3B36D3C, *(int*)0x3B36D38);
		if (!g_nBlockers)
			Draw_Text(1, row++, c, "  blocker: none found alone (needs several entries together)");
		for (int i = 0; i < g_nBlockers; i++)
		{
			const Blocker& bl = g_blockers[i];
			if (bl.owner)
				Draw_Text(1, row++, c, "  blocker: flags %08X dynamic obj %p task %p exec %06X", bl.flags, bl.obj, bl.owner, (unsigned)bl.exec);
			else
				Draw_Text(1, row++, c, "  blocker: flags %08X landtable COL #%d obj %p", bl.flags, bl.col, bl.obj);
		}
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
