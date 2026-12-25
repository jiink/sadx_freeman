// HL1-style arsenal: ammo pools, clip/reload rules, fire rates, spreads and
// projectile behaviour follow Half-Life 1's single-player values (distances are
// converted with kHL). The first-person models are HL's own v_*.mdl files read
// from the user's install (studio.cpp); simple boxes are drawn if they're missing.
#include "common.h"
#include <vector>

static constexpr float dt = 1.0f / 60.0f;

enum Ammo
{
	A_NONE, A_9MM, A_357, A_BUCK, A_BOLT, A_ROCKET, A_URANIUM, A_ARGREN, A_HORNET,
	A_HANDGREN, A_SATCHEL, A_TRIPMINE, A_SNARK, A_COUNT
};
static const int kMaxAmmo[A_COUNT] = { 0, 250, 36, 125, 50, 5, 100, 10, 8, 10, 5, 5, 15 };

enum Weap
{
	W_CROWBAR, W_GLOCK, W_PYTHON, W_MP5, W_SHOTGUN, W_CROSSBOW, W_RPG, W_GAUSS, W_EGON,
	W_HORNET, W_HANDGREN, W_SATCHEL, W_TRIPMINE, W_SNARK, W_COUNT
};

struct WeapDef
{
	const char* name;
	int slot, pos;
	Ammo ammo1, ammo2;
	int clip;          // -1 = no clip (fires straight from reserve)
	float reloadTime;
	const char* drawSound;
};

static const WeapDef kWeap[W_COUNT] = {
	{ "Crowbar",            1, 0, A_NONE,     A_NONE,   -1, 0,    nullptr },
	{ "9mm Pistol",         2, 0, A_9MM,      A_NONE,   17, 1.5f, "items/gunpickup2.wav" },
	{ ".357 Magnum",        2, 1, A_357,      A_NONE,    6, 2.0f, "items/gunpickup2.wav" },
	{ "MP5",                3, 0, A_9MM,      A_ARGREN, 50, 1.5f, "items/gunpickup2.wav" },
	{ "Shotgun",            3, 1, A_BUCK,     A_NONE,    8, 0,    "items/gunpickup2.wav" },
	{ "Crossbow",           3, 2, A_BOLT,     A_NONE,    5, 4.5f, "items/gunpickup2.wav" },
	{ "RPG",                4, 0, A_ROCKET,   A_NONE,    1, 2.0f, "items/gunpickup2.wav" },
	{ "Tau Cannon",         4, 1, A_URANIUM,  A_NONE,   -1, 0,    "items/gunpickup2.wav" },
	{ "Gluon Gun",          4, 2, A_URANIUM,  A_NONE,   -1, 0,    "items/gunpickup2.wav" },
	{ "Hivehand",           4, 3, A_HORNET,   A_NONE,   -1, 0,    "agrunt/ag_fire1.wav" },
	{ "Hand Grenade",       5, 0, A_HANDGREN, A_NONE,   -1, 0,    nullptr },
	{ "Satchel Charge",     5, 1, A_SATCHEL,  A_NONE,   -1, 0,    nullptr },
	{ "Laser Tripmine",     5, 2, A_TRIPMINE, A_NONE,   -1, 0,    "weapons/mine_deploy.wav" },
	{ "Snarks",             5, 3, A_SNARK,    A_NONE,   -1, 0,    "squeek/sqk_hunt1.wav" },
};

// First-person model per weapon: file, draw anim, idles (main + fidgets), and the
// variants HL uses when the weapon is empty (crossbow/RPG show it unloaded).
struct VmDef { const char* mdl; const char* draw; const char* idles; const char* drawEmpty; const char* idlesEmpty; };
static const VmDef kVm[W_COUNT] = {
	{ "v_crowbar",      "draw",   "idle1 idle2 idle3",          nullptr, nullptr },
	{ "v_9mmhandgun",   "draw",   "idle1 idle2 idle3",          nullptr, nullptr },
	{ "v_357",          "draw",   "idle1 idle2 idle3 fidget1",  nullptr, nullptr },
	{ "v_9mmar",        "deploy", "longidle idle1",             nullptr, nullptr },
	{ "v_shotgun",      "draw",   "sm_idle idle4 deepidle",     nullptr, nullptr },
	{ "v_crossbow",     "draw1",  "idle1 fidget1",              "draw2", "idle2 fidget2" },
	{ "v_rpg",          "draw1",  "idle fidget",                "draw2", "idle2 fidget2" },
	{ "v_gauss",        "draw",   "idle idle2 fidget",          nullptr, nullptr },
	{ "v_egon",         "draw",   "idle1 fidget1",              nullptr, nullptr },
	{ "v_hgun",         "up",     "idle1 fidgetSway fidgetShake", nullptr, nullptr },
	{ "v_grenade",      "draw",   "idle fidget",                nullptr, nullptr },
	{ "v_satchel",      "draw",   "idle1 fidget1",              nullptr, nullptr },
	{ "v_tripmine",     "draw",   "idle1 idle2 fidget",         nullptr, nullptr },
	{ "v_squeak",       "up",     "idle1 fidgetfit fidgetnip",  nullptr, nullptr },
};
// Weapons the player never gets: their code stays, but they can't be held, selected or refilled.
static bool Removed(int w) { return w == W_HORNET || w == W_SATCHEL || w == W_TRIPMINE || w == W_SNARK; }

static const VmDef kVmRadio = { "v_satchel_radio", "draw", "idle1 fidget1", nullptr, nullptr };

// ------------------------------------------------------------------ state
static float g_t = 0;                 // seconds of unpaused gameplay
static int g_cur = W_GLOCK, g_last = W_CROWBAR;
static int g_clip[W_COUNT];
static int g_ammo[A_COUNT];
static float g_nextPrimary = 0, g_nextSecondary = 0, g_reloadEnd = 0, g_deployEnd = 0;
static bool g_reloading = false;
static float g_hudSwitchUntil = 0;
static float g_kick = 0;              // viewmodel recoil 0..1
static float g_swing = 0;             // crowbar swing anim 0..1
static int g_muzzleFrames = 0;
static float g_hornetRegen = 0;

// Weapon-specific state
static int g_sgReloadState = 0;       // 0 idle, 1 starting, 2 inserting
static float g_sgNextShell = 0;
static bool g_rpgLaser = true;      // laser guidance for single rockets (always on)
// RPG lock-on volley (alt-fire), after Gamma's own lock-on laser: hold alt and sweep the
// crosshair over enemies to lock them, release to fire one homing rocket at each.
static constexpr int kMaxLocks = 8;
static std::vector<task*> g_locks;
static bool g_painting = false;
static float g_nextLock = 0;
static int g_gaussState = 0;          // 0 idle, 1 charging
static float g_gaussStart = 0, g_gaussNextAmmo = 0;
static int g_gaussSound = 0;
static bool g_egonOn = false;
static float g_egonStart = 0, g_egonNextDmg = 0, g_egonNextAmmo = 0;
static int g_egonSound = 0;
static float g_grenPin = 0;           // time pin was pulled, 0 = not held
static bool g_satchelOut = false;
static float g_vmRedrawAt = 0;        // throwables: bring the next one up after the throw anim
static int g_crowbarSwing = 0;
static bool g_vmHaveModel = false;    // current weapon's v_ model loaded
static const VmDef* g_vmDef = nullptr;
static bool g_vmEmpty = false;
static NJS_VECTOR g_laserDot{};
static bool g_laserDotValid = false;

static Target g_targets[256];
static int g_nTargets = 0;

static void Anim(const char* seq) { Viewmodel_Play(seq); }

// ------------------------------------------------------------------ fx
// width > 0: drawn as a thick streak (SA units) instead of a 1px line; puff: a soft round smoke sprite of radius width.
struct Particle { NJS_VECTOR pos, vel; float life, maxLife; uint32_t color; float len; bool grav; float width = 0; bool puff = false; };
static std::vector<Particle> g_parts;
struct Beam { NJS_VECTOR a, b; float life, maxLife; uint32_t color; int style; float width; };
static std::vector<Beam> g_beams;

static void Sparks(const NJS_VECTOR& at, const NJS_VECTOR& n, int count, uint32_t color, float speed = 1.2f, float width = 0)
{
	for (int i = 0; i < count && g_parts.size() < 600; i++)
	{
		NJS_VECTOR v = Norm(n + V3(Frand(-0.8f, 0.8f), Frand(-0.8f, 0.8f), Frand(-0.8f, 0.8f))) * Frand(0.3f, 1.0f) * speed;
		float life = Frand(0.2f, 0.5f);
		g_parts.push_back({ at, v, life, life, color, 1.2f, true, width });
	}
}

static void AddBeam(const NJS_VECTOR& a, const NJS_VECTOR& b, float life, uint32_t color, int style = 0, float width = 0)
{
	g_beams.push_back({ a, b, life, life, color, style, width });
}

static void Explode(const NJS_VECTOR& at, float damage, float radiusHL)
{
	Draw_Explosion(at, 1.0f + damage / 100.0f);
	static const char* snd[] = { "weapons/explode3.wav", "weapons/explode4.wav", "weapons/explode5.wav" };
	Audio_Play(snd[rand() % 3]);
	Sparks(at, V3(0, 1, 0), 30, 0xFFFFB040, 3.0f);
	RadiusDamage(at, radiusHL, damage, true);
	if (playertwp[0] && Len(playertwp[0]->pos - at) < radiusHL * kHL)
		AddViewPunch(Frand(-4.0f, 4.0f));
}

// ------------------------------------------------------------------ projectiles
enum ProjType { P_ARGREN, P_ROCKET, P_BOLT, P_HORNET, P_HORNET_FAST, P_HANDGREN, P_SATCHEL, P_TRIPMINE, P_SNARK };
struct Proj
{
	ProjType type;
	NJS_VECTOR pos, vel, normal;
	float born, fuse;
	bool stuck, armed;
	float speed;
	task* target;
	float nextThink;
	NJS_VECTOR beamEnd;
	bool dead;
	NJS_VECTOR heading;   // grenades: horizontal travel direction (kept once they stop)
	float spin, spinRate; // grenades: tumble angle / speed (radians, rad/s)
	int sound;            // rockets: looping flight sound handle
	float ignite;         // rockets: seconds after launch the motor lights (0 = HL's 0.4)
};
static std::vector<Proj> g_proj;

static Proj& Spawn(ProjType t, const NJS_VECTOR& pos, const NJS_VECTOR& vel)
{
	Proj p{};
	p.type = t;
	p.pos = pos;
	p.vel = vel;
	p.born = g_t;
	p.speed = Len(vel);
	p.heading = Norm(V3(vel.x, 0, vel.z));
	if (Len(p.heading) < 0.5f) p.heading = Norm(V3(g_view.fwd.x, 0, g_view.fwd.z));
	p.spinRate = -Frand(100.0f, 500.0f) * kPi / 180.0f; // HL1 grenades: avelocity.x = -100..-500 deg/s
	g_proj.push_back(p);
	return g_proj.back();
}

static NJS_VECTOR PlayerVel()
{
	// Approximate world velocity of Gamma from frame-to-frame motion.
	static NJS_VECTOR last{};
	static float lastT = -1;
	static NJS_VECTOR vel{};
	if (playertwp[0] && lastT != g_t)
	{
		NJS_VECTOR p = playertwp[0]->pos;
		vel = (p - last) * 60.0f;
		if (Len(vel) > 300.0f) vel = V3(0, 0, 0);
		last = p;
		lastT = g_t;
	}
	return vel;
}

static bool HitTargetsAlong(const NJS_VECTOR& a, const NJS_VECTOR& b, float pad, int* who, float* at)
{
	NJS_VECTOR d = b - a;
	float len = Len(d);
	if (len < 1e-4f)
		return false;
	NJS_VECTOR dir = d * (1.0f / len);
	for (int i = 0; i < g_nTargets; i++)
	{
		Target t = g_targets[i];
		t.radius += pad;
		float dist;
		if (RayTargets(&t, 1, a, dir, len, &dist) == 0)
		{
			*who = i;
			*at = dist;
			return true;
		}
	}
	return false;
}

static task* NearestVisibleTarget(const NJS_VECTOR& from, float maxDist, const NJS_VECTOR* coneDir = nullptr, float coneDot = -1.0f)
{
	task* best = nullptr;
	float bestD = maxDist;
	for (int i = 0; i < g_nTargets; i++)
	{
		if (!g_targets[i].lockable)
			continue;
		NJS_VECTOR to = g_targets[i].center - from;
		float d = Len(to);
		if (d >= bestD)
			continue;
		if (coneDir && Dot(Norm(to), *coneDir) < coneDot)
			continue;
		TraceResult tr = TraceWorld(from, g_targets[i].center, 0.3f);
		if (tr.hit && Len(tr.end - g_targets[i].center) > g_targets[i].radius + 2.0f)
			continue;
		best = g_targets[i].tp;
		bestD = d;
	}
	return best;
}

static const Target* FindTarget(task* tp)
{
	for (int i = 0; i < g_nTargets; i++)
		if (g_targets[i].tp == tp)
			return &g_targets[i];
	return nullptr;
}

static void BounceMove(Proj& p, float radius, float gravScale, float bounce, float friction, const char* bounceSnd)
{
	p.vel.y -= 800.0f * kHL * gravScale * dt;
	NJS_VECTOR next = p.pos + p.vel * dt;
	TraceResult tr = TraceWorld(p.pos, next, radius);
	if (tr.hit)
	{
		NJS_VECTOR n = tr.normal;
		float vn = Dot(p.vel, n);
		if (vn < 0)
		{
			p.vel = p.vel - n * (vn * (1.0f + bounce));
			p.vel = p.vel * friction;
			if (bounceSnd && Len(p.vel) > 20.0f * kHL)
				Audio_Play(bounceSnd, 0.6f);
		}
		p.pos = tr.end;
		if (Len(p.vel) < 15.0f * kHL && n.y > 0.5f)
			p.vel = V3(0, 0, 0);
	}
	else
	{
		p.pos = next;
	}
}

static void StopProjectileSound(Proj& p)
{
	if (p.sound)
	{
		Audio_Stop(p.sound);
		p.sound = 0;
	}
}

// HL1 attenuation 0.5 (the rocket's): fades out linearly by 2000 HL units.
static float RocketVolume(const NJS_VECTOR& at)
{
	return fmaxf(0.0f, 1.0f - Len(at - g_view.eye) / (2000.0f * kHL));
}

static void Tumble(Proj& p)
{
	NJS_VECTOR h = V3(p.vel.x, 0, p.vel.z);
	if (Len(h) > 2.0f * kHL)
		p.heading = Norm(h);
	if (Len(p.vel) > 1e-3f)
		p.spin = fmodf(p.spin + p.spinRate * dt, 2 * kPi);
	else
	{
		// At rest: settle back to the model's own pose (upright or flipped, whichever is nearer).
		float target = roundf(p.spin / kPi) * kPi;
		p.spin += (target - p.spin) * 0.2f;
	}
}

static bool RocketLit(const Proj& p) { return g_t - p.born > (p.ignite > 0 ? p.ignite : 0.4f); }

static void UpdateProjectiles()
{
	for (size_t i = 0; i < g_proj.size(); i++)
	{
		Proj& p = g_proj[i];
		if (p.dead)
			continue;
		float age = g_t - p.born;
		int who;
		float hitAt;
		switch (p.type)
		{
		case P_ARGREN:
		case P_ROCKET:
		case P_BOLT:
		case P_HORNET:
		case P_HORNET_FAST:
		{
			if (p.type == P_ARGREN)
			{
				p.vel.y -= 800.0f * kHL * 0.5f * dt;
				Tumble(p);
			}
			if (p.type == P_ROCKET)
			{
				// Ignite after 0.4s, then accelerate; home on a locked target, or follow the laser dot.
				if (RocketLit(p))
				{
					if (!p.sound) // HL1 IgniteThink: rocket1.wav loops on the rocket while it flies
						p.sound = Audio_PlayLoop("weapons/rocket1.wav", RocketVolume(p.pos));
					else
						Audio_SetVolume(p.sound, RocketVolume(p.pos));
					p.speed = fminf(p.speed + 1500.0f * kHL * dt * 2.0f, 2000.0f * kHL);
					NJS_VECTOR dir = Norm(p.vel);
					if (p.target)
					{
						if (const Target* t = FindTarget(p.target))
							dir = Norm(dir * 0.7f + Norm(t->center - p.pos) * 0.3f);
						else
							p.target = nullptr; // target gone: fly on straight
					}
					else if (g_rpgLaser && g_cur == W_RPG && g_laserDotValid)
					{
						NJS_VECTOR want = Norm(g_laserDot - p.pos);
						dir = Norm(dir * 0.85f + want * 0.15f);
					}
					p.vel = dir * p.speed;
					if (rand() % 2)
					{
						NJS_VECTOR tail = p.pos - Norm(p.vel) * (14.0f * kHL);
						g_parts.push_back({ tail, V3(Frand(-.05f, .05f), Frand(0, .06f), Frand(-.05f, .05f)), 0.8f, 0.8f, 0x80A0A0A0, 0, false, 0.5f, true });
					}
				}
			}
			if (p.type == P_HORNET)
			{
				if (g_t >= p.nextThink)
				{
					p.nextThink = g_t + 0.1f;
					NJS_VECTOR dir = Norm(p.vel);
					if (!p.target || !FindTarget(p.target))
						p.target = NearestVisibleTarget(p.pos, 512.0f * kHL, &dir, 0.0f);
				}
				if (const Target* t = p.target ? FindTarget(p.target) : nullptr)
				{
					NJS_VECTOR want = Norm(t->center - p.pos);
					p.vel = Norm(Norm(p.vel) * 0.8f + want * 0.2f) * p.speed;
				}
			}
			NJS_VECTOR next = p.pos + p.vel * dt;
			bool hitT = HitTargetsAlong(p.pos, next, 1.0f, &who, &hitAt);
			TraceResult tr = TraceWorld(p.pos, next, 0.5f);
			float worldAt = tr.hit ? Len(tr.end - p.pos) : 1e9f;
			if (hitT && hitAt <= worldAt)
			{
				NJS_VECTOR at = p.pos + Norm(p.vel) * hitAt;
				if (p.type == P_ARGREN) Explode(at, 100, 250);
				else if (p.type == P_ROCKET) Explode(at, 100, 250);
				else if (p.type == P_BOLT)
				{
					DamageTarget(g_targets[who].tp, at, 50);
					Audio_Play("weapons/xbow_hitbod1.wav");
				}
				else
				{
					DamageTarget(g_targets[who].tp, at, 7);
					Audio_Play("hornet/ag_hornethit1.wav", 0.7f);
				}
				p.dead = true;
			}
			else if (tr.hit)
			{
				if (p.type == P_ARGREN || p.type == P_ROCKET) Explode(tr.end, 100, 250);
				else if (p.type == P_BOLT)
				{
					p.type = P_BOLT;
					p.stuck = true;
					p.pos = tr.end;
					p.born = g_t;
					Audio_Play("weapons/xbow_hit1.wav");
					Sparks(tr.end, tr.normal, 6, 0xFFFFE080);
					g_proj[i].vel = Norm(p.vel) * 0.001f;
					continue;
				}
				else
					Audio_Play("hornet/ag_hornethit2.wav", 0.5f);
				if (!(p.type == P_BOLT && p.stuck))
					p.dead = true;
			}
			else
			{
				p.pos = next;
			}
			float maxAge = p.type == P_HORNET ? 4.0f : p.type == P_HORNET_FAST ? 2.0f : 10.0f;
			if (age > maxAge)
				p.dead = true;
			break;
		}
		case P_HANDGREN:
			BounceMove(p, 0.8f, 1.0f, 0.3f, 0.8f, "weapons/grenade_hit1.wav");
			Tumble(p);
			if (g_t >= p.fuse)
			{
				Explode(p.pos + V3(0, 1, 0), 100, 250);
				p.dead = true;
			}
			break;
		case P_SATCHEL:
			BounceMove(p, 0.8f, 1.0f, 0.2f, 0.6f, "weapons/g_bounce1.wav");
			break;
		case P_SNARK:
		{
			BounceMove(p, 0.6f, 1.0f, 0.3f, 0.9f, nullptr);
			if (age > 15.0f)
			{
				Audio_Play("squeek/sqk_blast1.wav");
				Sparks(p.pos, V3(0, 1, 0), 20, 0xFFFFE000, 1.5f);
				RadiusDamage(p.pos, 60, 5, false);
				p.dead = true;
				break;
			}
			if (g_t >= p.nextThink)
			{
				p.nextThink = g_t + Frand(0.4f, 0.7f);
				const Target* t = p.target ? FindTarget(p.target) : nullptr;
				if (!t)
				{
					p.target = NearestVisibleTarget(p.pos, 512.0f * kHL);
					t = p.target ? FindTarget(p.target) : nullptr;
				}
				if (t)
				{
					NJS_VECTOR to = Norm(t->center - p.pos);
					p.vel = to * (300.0f * kHL) + V3(0, 180.0f * kHL, 0);
					static const char* hunt[] = { "squeek/sqk_hunt1.wav", "squeek/sqk_hunt2.wav", "squeek/sqk_hunt3.wav" };
					Audio_Play(hunt[rand() % 3], 0.5f, 1.0f + (age / 15.0f) * 0.5f);
				}
				else if (p.vel.y == 0)
				{
					p.vel = V3(Frand(-1, 1), 0, Frand(-1, 1)) * (150.0f * kHL) + V3(0, 120.0f * kHL, 0);
				}
			}
			if (HitTargetsAlong(p.pos, p.pos + p.vel * dt, 1.0f, &who, &hitAt) && g_t >= p.fuse)
			{
				DamageTarget(g_targets[who].tp, p.pos, 10);
				Audio_Play("squeek/sqk_deploy1.wav", 0.7f);
				p.fuse = g_t + 0.3f; // bite cooldown
			}
			break;
		}
		case P_TRIPMINE:
		{
			if (!p.armed)
			{
				if (age > 2.5f)
				{
					p.armed = true;
					Audio_Play("weapons/mine_activate.wav");
					TraceResult tr = TraceWorld(p.pos + p.normal * 0.5f, p.pos + p.normal * (2048.0f * kHL), 0.2f);
					p.beamEnd = tr.end;
				}
				break;
			}
			if (HitTargetsAlong(p.pos, p.beamEnd, 0.0f, &who, &hitAt))
			{
				Explode(p.pos + p.normal * 1.0f, 150, 375);
				p.dead = true;
			}
			break;
		}
		}
		if (p.type == P_BOLT && p.stuck && age > 10.0f)
			p.dead = true;
	}
	// Compact (Explode can push new particles, never projectiles, so indices are stable).
	size_t w = 0;
	for (size_t i = 0; i < g_proj.size(); i++)
	{
		if (g_proj[i].dead)
			StopProjectileSound(g_proj[i]);
		else
			g_proj[w++] = g_proj[i];
	}
	g_proj.resize(w);
}

// ------------------------------------------------------------------ hitscan
static NJS_VECTOR AimOrigin() { return g_view.eye; }

static void FireBullets(int count, float spread, float damage, float rangeHL, bool tracer)
{
	NJS_VECTOR o = AimOrigin();
	for (int i = 0; i < count; i++)
	{
		float x = Frand(-0.5f, 0.5f) + Frand(-0.5f, 0.5f);
		float y = Frand(-0.5f, 0.5f) + Frand(-0.5f, 0.5f);
		NJS_VECTOR dir = Norm(g_view.fwd + g_view.right * (x * spread) + g_view.up * (y * spread));
		float range = rangeHL * kHL;
		TraceResult tr = TraceWorld(o, o + dir * range, 0.2f);
		float worldD = tr.hit ? Len(tr.end - o) : range;
		float td;
		int t = RayTargets(g_targets, g_nTargets, o, dir, worldD, &td);
		NJS_VECTOR end;
		if (t >= 0)
		{
			end = o + dir * td;
			DamageTarget(g_targets[t].tp, end, damage);
			Sparks(end, dir * -1.0f, 4, 0xFFFF6040, 1.2f, 0.06f);
		}
		else
		{
			end = tr.end;
			if (tr.hit)
			{
				Sparks(end, tr.normal, 3, 0xFFFFE0A0, 1.2f, 0.06f);
				if (rand() % 3 == 0)
				{
					static const char* ric[] = { "weapons/ric1.wav", "weapons/ric2.wav", "weapons/ric3.wav", "weapons/ric4.wav", "weapons/ric5.wav" };
					Audio_Play(ric[rand() % 5], 0.4f);
				}
			}
		}
		if (tracer)
			AddBeam(o + g_view.fwd * 6.0f - g_view.up * 1.5f + g_view.right * 1.5f, end, 0.05f, 0xC0FFE080, 0);
	}
	g_muzzleFrames = 2;
}

static bool UseAmmo(Ammo a, int n)
{
	if (g_ammo[a] < n)
		return false;
	g_ammo[a] -= n;
	return true;
}

static void EmptySound()
{
	Audio_Play("weapons/357_cock1.wav", 0.8f);
}

// Clip-based helpers --------------------------------------------------------
static bool CanReload()
{
	const WeapDef& d = kWeap[g_cur];
	return d.clip > 0 && g_clip[g_cur] < d.clip && g_ammo[d.ammo1] > 0 && !g_reloading;
}

static void StartReload()
{
	if (!CanReload())
		return;
	if (g_cur == W_SHOTGUN)
	{
		if (g_sgReloadState == 0)
		{
			Anim("start_reload");
			g_sgReloadState = 1;
			g_sgNextShell = g_t + 0.6f;
			g_nextPrimary = g_nextSecondary = g_t + 0.6f;
		}
		return;
	}
	g_reloading = true;
	g_reloadEnd = g_t + kWeap[g_cur].reloadTime;
	g_view.zoomFov = 0;
	Anim(g_cur == W_GLOCK && g_clip[g_cur] > 0 ? "reload_noshot" : "reload");
	switch (g_cur)
	{
	case W_PYTHON: Audio_Play("weapons/357_reload1.wav"); break;
	case W_CROSSBOW: Audio_Play("weapons/xbow_reload1.wav"); break;
	case W_MP5: Audio_Play("items/clipinsert1.wav"); break;
	default: Audio_Play("items/9mmclip1.wav"); break;
	}
}

static void FinishReload()
{
	const WeapDef& d = kWeap[g_cur];
	int need = d.clip - g_clip[g_cur];
	int take = need < g_ammo[d.ammo1] ? need : g_ammo[d.ammo1];
	g_clip[g_cur] += take;
	g_ammo[d.ammo1] -= take;
	g_reloading = false;
}

// Returns true if a round was consumed from the clip (or auto-reload was started).
static bool TakeClipRound(int n = 1)
{
	if (g_clip[g_cur] >= n)
	{
		g_clip[g_cur] -= n;
		return true;
	}
	if (g_clip[g_cur] == 0 && g_ammo[kWeap[g_cur].ammo1] > 0)
		StartReload();
	else
		EmptySound();
	return false;
}

// ------------------------------------------------------------------ weapon behaviours
static void Crowbar()
{
	if (g_t < g_nextPrimary || !(g_in.fire))
		return;
	NJS_VECTOR o = AimOrigin();
	float range = 32.0f * kHL + 4.0f; // HL reach + a little for Gamma's bulk
	g_swing = 1.0f;
	// Head-hull style: accept anything in a short cone in front of us.
	int best = -1;
	float bestD = 1e9f;
	for (int i = 0; i < g_nTargets; i++)
	{
		NJS_VECTOR to = g_targets[i].center - o;
		float d = Len(to) - g_targets[i].radius;
		if (d < range && d < bestD && Dot(Norm(to), g_view.fwd) > 0.6f)
		{
			best = i;
			bestD = d;
		}
	}
	static const char* hitAnim[3] = { "attack1", "attack2hit", "attack3hit" };
	static const char* missAnim[3] = { "attack1miss", "attack2", "attack3" };
	int sw = g_crowbarSwing++ % 3;
	if (best >= 0)
	{
		Anim(hitAnim[sw]);
		DamageTarget(g_targets[best].tp, g_targets[best].center, 10);
		static const char* hb[] = { "weapons/cbar_hitbod1.wav", "weapons/cbar_hitbod2.wav", "weapons/cbar_hitbod3.wav" };
		Audio_Play(hb[rand() % 3]);
		g_nextPrimary = g_t + 0.25f;
		AddViewPunch(-2);
		return;
	}
	TraceResult tr = TraceWorld(o, o + g_view.fwd * range, 0.3f);
	Anim(tr.hit ? hitAnim[sw] : missAnim[sw]);
	if (tr.hit)
	{
		Audio_Play(rand() % 2 ? "weapons/cbar_hit1.wav" : "weapons/cbar_hit2.wav");
		Sparks(tr.end, tr.normal, 5, 0xFFFFE0A0, 1.2f, 0.06f);
		g_nextPrimary = g_t + 0.25f;
	}
	else
	{
		Audio_Play("weapons/cbar_miss1.wav");
		g_nextPrimary = g_t + 0.5f;
	}
}

static void Glock()
{
	bool prim = g_in.fire && g_t >= g_nextPrimary;
	bool sec = !prim && g_in.alt && g_t >= g_nextSecondary;
	if (!prim && !sec)
		return;
	if (!TakeClipRound())
	{
		g_nextPrimary = g_nextSecondary = g_t + 0.2f;
		return;
	}
	FireBullets(1, sec ? 0.1f : 0.01f, 8, 8192, false);
	Audio_Play("weapons/pl_gun3.wav");
	Anim(g_clip[W_GLOCK] == 0 ? "shoot_empty" : "shoot");
	AddViewPunch(-2);
	g_kick = 1;
	g_nextPrimary = g_nextSecondary = g_t + (sec ? 0.2f : 0.3f);
}

static void Python()
{
	if (!g_in.firePressed && !(g_in.fire && g_t >= g_nextPrimary + 0.1f))
		return;
	if (g_t < g_nextPrimary)
		return;
	if (!TakeClipRound())
	{
		g_nextPrimary = g_t + 0.15f;
		return;
	}
	FireBullets(1, 0.01745f, 40, 8192, false);
	Audio_Play(rand() % 2 ? "weapons/357_shot1.wav" : "weapons/357_shot2.wav");
	Anim("fire1");
	AddViewPunch(-10);
	g_kick = 1.5f;
	g_nextPrimary = g_t + 0.75f;
}

static void MP5()
{
	if (g_in.fire && g_t >= g_nextPrimary)
	{
		if (TakeClipRound())
		{
			FireBullets(1, 0.05234f, 5, 8192, rand() % 2 == 0);
			static const char* s[] = { "weapons/hks1.wav", "weapons/hks2.wav", "weapons/hks3.wav" };
			Audio_Play(s[rand() % 3]);
			Anim("shoot");
			AddViewPunch(Frand(-2, 2));
			g_kick = 0.6f;
			g_nextPrimary = g_t + 0.1f;
		}
		else
			g_nextPrimary = g_t + 0.15f;
	}
	if (g_in.altPressed && g_t >= g_nextSecondary)
	{
		if (UseAmmo(A_ARGREN, 1))
		{
			NJS_VECTOR o = AimOrigin() + g_view.fwd * 3.0f;
			Spawn(P_ARGREN, o, g_view.fwd * (800.0f * kHL) + PlayerVel());
			Audio_Play(rand() % 2 ? "weapons/glauncher.wav" : "weapons/glauncher2.wav");
			Anim("grenade");
			AddViewPunch(-10);
			g_kick = 1.5f;
			g_nextPrimary = g_nextSecondary = g_t + 1.0f;
		}
		else
		{
			EmptySound();
			g_nextSecondary = g_t + 0.2f;
		}
	}
}

static void Shotgun()
{
	// Shell-by-shell reload like HL1, interruptible by firing.
	if (g_sgReloadState && !(g_in.fire || g_in.alt))
	{
		if (g_t >= g_sgNextShell)
		{
			if (g_clip[W_SHOTGUN] >= 8 || g_ammo[A_BUCK] <= 0)
			{
				g_sgReloadState = 0;
				Audio_Play("weapons/scock1.wav");
				Anim("pump");
				g_nextPrimary = g_nextSecondary = g_t + 0.5f;
				return;
			}
			g_sgReloadState = 2;
			g_clip[W_SHOTGUN]++;
			g_ammo[A_BUCK]--;
			Audio_Play(rand() % 2 ? "weapons/reload1.wav" : "weapons/reload3.wav");
			Anim("reload");
			g_sgNextShell = g_t + 0.5f;
		}
		return;
	}
	if (g_sgReloadState && g_clip[W_SHOTGUN] > 0)
		g_sgReloadState = 0;

	if (g_in.fire && g_t >= g_nextPrimary)
	{
		if (g_clip[W_SHOTGUN] <= 0) { if (g_ammo[A_BUCK] > 0) StartReload(); else EmptySound(); g_nextPrimary = g_t + 0.2f; return; }
		g_clip[W_SHOTGUN]--;
		FireBullets(6, 0.08716f, 5, 2048, false);
		Audio_Play("weapons/sbarrel1.wav");
		Anim("shoot");
		AddViewPunch(-5);
		g_kick = 1.2f;
		g_nextPrimary = g_nextSecondary = g_t + 0.75f;
	}
	else if (g_in.alt && g_t >= g_nextSecondary)
	{
		if (g_clip[W_SHOTGUN] < 2) { if (g_clip[W_SHOTGUN] == 1) { g_in.fire = true; Shotgun(); } else if (g_ammo[A_BUCK] > 0) StartReload(); else EmptySound(); g_nextSecondary = g_t + 0.2f; return; }
		g_clip[W_SHOTGUN] -= 2;
		FireBullets(12, 0.17365f, 5, 2048, false);
		Audio_Play("weapons/dbarrel1.wav");
		Anim("shoot_big");
		AddViewPunch(-10);
		g_kick = 2.0f;
		g_nextPrimary = g_nextSecondary = g_t + 1.5f;
	}
}

static void Crossbow()
{
	if (g_in.altPressed && g_t >= g_nextSecondary)
	{
		g_view.zoomFov = g_view.zoomFov > 0 ? 0 : 20.0f;
		g_nextSecondary = g_t + 1.0f;
	}
	if (g_in.fire && g_t >= g_nextPrimary)
	{
		if (!TakeClipRound())
		{
			g_nextPrimary = g_t + 0.2f;
			return;
		}
		NJS_VECTOR o = AimOrigin() + g_view.fwd * 2.0f - g_view.up * 0.5f;
		Proj& b = Spawn(P_BOLT, o, g_view.fwd * (2000.0f * kHL));
		b.stuck = false;
		Audio_Play("weapons/xbow_fire1.wav");
		Anim(g_clip[W_CROSSBOW] > 0 ? "fire1" : "fire3");
		AddViewPunch(-2);
		g_kick = 0.8f;
		g_nextPrimary = g_t + 0.75f;
		if (g_clip[W_CROSSBOW] == 0)
			g_view.zoomFov = 0;
	}
}

// The visible target nearest the crosshair that isn't locked yet: within 3 degrees of
// the target's silhouette, in range, and not behind a wall.
static task* PaintTarget()
{
	NJS_VECTOR o = AimOrigin();
	task* best = nullptr;
	float bestAng = 1e9f;
	for (int i = 0; i < g_nTargets; i++)
	{
		const Target& t = g_targets[i];
		if (!t.lockable)
			continue;
		NJS_VECTOR to = t.center - o;
		float d = Len(to);
		if (d < 1.0f || d > 2048.0f * kHL)
			continue;
		float ang = acosf(fminf(fmaxf(Dot(to * (1.0f / d), g_view.fwd), -1.0f), 1.0f));
		float allowed = atanf(t.radius / d) + 3.0f * kPi / 180.0f;
		if (ang > allowed || ang >= bestAng)
			continue;
		bool locked = false;
		for (task* l : g_locks) if (l == t.tp) locked = true;
		if (locked)
			continue;
		TraceResult tr = TraceWorld(o, t.center, 0.3f);
		if (tr.hit && Len(tr.end - t.center) > t.radius + 2.0f)
			continue;
		best = t.tp;
		bestAng = ang;
	}
	return best;
}

static void FireVolley()
{
	if (!TakeClipRound()) // the whole volley costs one rocket
	{
		g_locks.clear();
		return;
	}
	int n = (int)g_locks.size();
	NJS_VECTOR o = AimOrigin() + g_view.fwd * 4.0f + g_view.right * 1.5f - g_view.up * 1.0f;
	for (int k = 0; k < n; k++)
	{
		// Fan out around the aim before the motors light and the rockets turn to their targets.
		float a = 2 * kPi * k / n + Frand(-0.3f, 0.3f);
		float spread = n > 1 ? 0.35f : 0.0f;
		NJS_VECTOR dir = Norm(g_view.fwd + g_view.right * (cosf(a) * spread) + g_view.up * (sinf(a) * spread + 0.1f));
		Proj& r = Spawn(P_ROCKET, o, dir * (250.0f * kHL) + PlayerVel());
		r.speed = 250.0f * kHL;
		r.target = g_locks[k];
		r.ignite = 0.15f + 0.03f * k;
	}
	g_locks.clear();
	Audio_Play("weapons/rocketfire1.wav");
	Anim("fire");
	AddViewPunch(-5);
	g_kick = 2.0f;
	g_nextPrimary = g_t + 1.5f;
	g_nextSecondary = g_t + 1.0f;
}

static void RPG()
{
	// Alt held: paint targets. Released: fire the volley.
	if (g_in.alt && (g_painting || g_t >= g_nextSecondary))
	{
		if (!g_painting)
		{
			if (g_clip[W_RPG] <= 0)
			{
				if (g_ammo[A_ROCKET] > 0) StartReload(); else EmptySound();
				g_nextSecondary = g_t + 0.5f;
				return;
			}
			g_painting = true;
			g_locks.clear();
			g_nextLock = g_t;
		}
		for (size_t i = 0; i < g_locks.size();) // drop targets that died meanwhile
			if (!FindTarget(g_locks[i])) g_locks.erase(g_locks.begin() + i); else i++;
		if (g_t >= g_nextLock && (int)g_locks.size() < kMaxLocks)
			if (task* t = PaintTarget())
			{
				g_locks.push_back(t);
				Audio_Play("buttons/blip1.wav", 0.6f, 0.9f + 0.08f * g_locks.size());
				g_nextLock = g_t + 0.08f;
			}
		return; // no single shots while painting
	}
	if (g_painting)
	{
		g_painting = false;
		if (!g_locks.empty())
			FireVolley();
		return;
	}
	if (g_in.fire && g_t >= g_nextPrimary)
	{
		if (!TakeClipRound())
		{
			g_nextPrimary = g_t + 0.2f;
			return;
		}
		NJS_VECTOR o = AimOrigin() + g_view.fwd * 4.0f + g_view.right * 1.5f - g_view.up * 1.0f;
		Proj& r = Spawn(P_ROCKET, o, g_view.fwd * (250.0f * kHL) + PlayerVel());
		r.speed = 250.0f * kHL;
		Audio_Play("weapons/rocketfire1.wav");
		Anim("fire");
		AddViewPunch(-5);
		g_kick = 2.0f;
		g_nextPrimary = g_t + 1.5f;
	}
}

static void GaussBeam(float damage, bool charged)
{
	NJS_VECTOR o = AimOrigin();
	NJS_VECTOR dir = g_view.fwd;
	NJS_VECTOR start = o + g_view.fwd * 5.0f + g_view.right * 1.5f - g_view.up * 1.5f;
	float dmg = damage;
	for (int bounce = 0; bounce < 10 && dmg > 10; bounce++)
	{
		float range = 8192.0f * kHL;
		TraceResult tr = TraceWorld(o, o + dir * range, 0.2f);
		float worldD = tr.hit ? Len(tr.end - o) : range;
		float td;
		int t = RayTargets(g_targets, g_nTargets, o, dir, worldD, &td);
		NJS_VECTOR end = t >= 0 ? o + dir * td : tr.end;
		AddBeam(bounce == 0 ? start : o, end, charged ? 0.3f : 0.15f, charged ? 0xFFFFFFFF : 0xFFFFB030, 1, charged ? 0.45f : 0.25f);
		if (t >= 0)
		{
			DamageTarget(g_targets[t].tp, end, dmg);
			Sparks(end, dir * -1.0f, 8, 0xFFFFA020, 2.0f, 0.15f);
			// HL1: beam continues through the victim with what damage it has left.
			o = end + dir * (g_targets[t].radius * 2.0f + 1.0f);
			dmg *= 0.6f;
			continue;
		}
		if (!tr.hit)
			break;
		Sparks(end, tr.normal, 8, 0xFFFFC040, 2.0f, 0.15f);
		float n = -Dot(dir, tr.normal);
		if (n < 0.5f)
		{
			// Shallow angle: reflect. HL1 reflects and drops damage by the reflect amount.
			dir = Norm(dir + tr.normal * (2.0f * n));
			o = end + dir * 0.5f;
			dmg *= (1.0f - n);
			RadiusDamage(end, dmg * n * 2.5f, dmg * n, false);
		}
		else if (charged)
		{
			// Punch-through on a charged shot: try to exit the wall a short distance on.
			NJS_VECTOR probe = end + dir * (8.0f * kHL * (dmg / 50.0f) + 2.0f);
			TraceResult back = TraceWorld(probe, end, 0.2f);
			if (back.hit && Len(back.end - end) > 0.1f)
			{
				RadiusDamage(back.end, dmg * 2.5f, dmg * 0.5f, false);
				o = probe;
				dmg *= 0.5f;
			}
			else break;
		}
		else break;
	}
	g_muzzleFrames = 2;
}

static void Gauss()
{
	if (g_gaussState == 1)
	{
		float charge = g_t - g_gaussStart;
		if (g_t >= g_gaussNextAmmo && charge < 4.0f)
		{
			if (UseAmmo(A_URANIUM, 1))
				g_gaussNextAmmo = g_t + 0.3f;
			else
				g_gaussNextAmmo = 1e9f; // out of ammo: hold charge
		}
		if (charge > 1.0f && Viewmodel_Playing("spinup"))
			Anim("spin");
		if (charge > 10.0f)
		{
			Viewmodel_Idle();
			// Overcharged: HL1 zaps the player. Discharge harmlessly here.
			Audio_Stop(g_gaussSound);
			g_gaussSound = 0;
			Audio_Play("weapons/electro4.wav");
			AddViewPunch(Frand(-10, 10));
			g_gaussState = 0;
			g_nextPrimary = g_nextSecondary = g_t + 1.0f;
			return;
		}
		if (!g_in.alt)
		{
			Audio_Stop(g_gaussSound);
			g_gaussSound = 0;
			float frac = fminf(charge / 4.0f, 1.0f);
			GaussBeam(200.0f * frac + 10.0f, true);
			Audio_Play("weapons/gauss2.wav", 1.0f, 0.85f + frac * 0.3f);
			Anim("fire2");
			AddViewPunch(-2 - 8 * frac);
			g_kick = 2.0f;
			g_gaussState = 0;
			g_nextPrimary = g_nextSecondary = g_t + 1.0f;
		}
		return;
	}
	if (g_in.alt && g_t >= g_nextSecondary)
	{
		if (!UseAmmo(A_URANIUM, 1)) { EmptySound(); g_nextSecondary = g_t + 0.5f; return; }
		g_gaussState = 1;
		g_gaussStart = g_t;
		g_gaussNextAmmo = g_t + 0.3f;
		g_gaussSound = Audio_PlayLoop("ambience/pulsemachine.wav");
		Anim("spinup");
		return;
	}
	if (g_in.fire && g_t >= g_nextPrimary)
	{
		if (!UseAmmo(A_URANIUM, 2)) { EmptySound(); g_nextPrimary = g_t + 0.5f; return; }
		GaussBeam(20, false);
		Audio_Play("weapons/gauss2.wav");
		Anim("fire2");
		AddViewPunch(-2);
		g_kick = 0.8f;
		g_nextPrimary = g_t + 0.2f;
	}
}

static void EgonStop()
{
	if (g_egonOn)
	{
		Audio_Stop(g_egonSound);
		g_egonSound = 0;
		Audio_Play("weapons/egon_off1.wav");
		g_egonOn = false;
		if (g_cur == W_EGON)
			Viewmodel_Idle();
		g_nextPrimary = g_t + 0.5f;
	}
}

static void Egon()
{
	if (!g_in.fire || g_ammo[A_URANIUM] <= 0)
	{
		if (g_in.fire && !g_egonOn && g_t >= g_nextPrimary) { EmptySound(); g_nextPrimary = g_t + 0.5f; }
		EgonStop();
		return;
	}
	if (!g_egonOn)
	{
		if (g_t < g_nextPrimary)
			return;
		g_egonOn = true;
		g_egonStart = g_t;
		g_egonNextDmg = g_t;
		g_egonNextAmmo = g_t;
		Audio_Play("weapons/egon_windup2.wav");
		g_egonSound = Audio_PlayLoop("weapons/egon_run3.wav", 0.9f);
		Anim("fire3");
	}
	if (g_t >= g_egonNextAmmo)
	{
		UseAmmo(A_URANIUM, 1);
		g_egonNextAmmo = g_t + 0.2f;
	}
	NJS_VECTOR o = AimOrigin();
	float range = 2048.0f * kHL;
	TraceResult tr = TraceWorld(o, o + g_view.fwd * range, 0.2f);
	float worldD = tr.hit ? Len(tr.end - o) : range;
	float td;
	int t = RayTargets(g_targets, g_nTargets, o, g_view.fwd, worldD, &td);
	NJS_VECTOR end = t >= 0 ? o + g_view.fwd * td : tr.end;
	if (g_t >= g_egonNextDmg)
	{
		g_egonNextDmg = g_t + 0.1f;
		if (t >= 0)
			DamageTarget(g_targets[t].tp, end, 14);
		else if (tr.hit)
			RadiusDamage(end, 30, 5, false);
	}
	NJS_VECTOR start = o + g_view.fwd * 5.0f + g_view.right * 1.8f - g_view.up * 1.8f;
	AddBeam(start, end, dt * 1.5f, 0xE08060FF, 2, 0.8f);
	AddBeam(start, end, dt * 1.5f, 0xC0FFFFFF, 3, 0.3f);
	if (tr.hit || t >= 0)
		Sparks(end, g_view.fwd * -1.0f, 2, 0xFFA080FF, 1.5f, 0.15f);
	g_kick = 0.15f + Frand(0, 0.1f);
}

static void Hornet()
{
	bool prim = g_in.fire && g_t >= g_nextPrimary;
	bool sec = !prim && g_in.alt && g_t >= g_nextSecondary;
	if (!prim && !sec)
		return;
	if (!UseAmmo(A_HORNET, 1))
	{
		g_nextPrimary = g_nextSecondary = g_t + 0.5f;
		return;
	}
	NJS_VECTOR o = AimOrigin() + g_view.fwd * 3.0f + g_view.right * 1.2f - g_view.up * 1.2f;
	if (sec)
	{
		// Secondary: rapid, straight, fast hornets in a rotating spread.
		static int phase = 0;
		phase = (phase + 1) % 8;
		NJS_VECTOR off = g_view.right * (cosf(phase * kPi / 4) * 0.08f) + g_view.up * (sinf(phase * kPi / 4) * 0.08f);
		Spawn(P_HORNET_FAST, o, Norm(g_view.fwd + off) * (1200.0f * kHL));
		g_nextPrimary = g_nextSecondary = g_t + 0.1f;
	}
	else
	{
		Proj& h = Spawn(P_HORNET, o, g_view.fwd * (300.0f * kHL) + PlayerVel() * 0.5f);
		h.speed = 600.0f * kHL;
		g_nextPrimary = g_nextSecondary = g_t + 0.25f;
	}
	static const char* s[] = { "agrunt/ag_fire1.wav", "agrunt/ag_fire2.wav", "agrunt/ag_fire3.wav" };
	Audio_Play(s[rand() % 3]);
	Anim("Shoot");
	AddViewPunch(Frand(-2, 0));
	g_kick = 0.5f;
	g_hornetRegen = g_t + 0.5f;
}

static void HandGrenade()
{
	if (g_grenPin == 0)
	{
		if (g_in.fire && g_t >= g_nextPrimary && g_ammo[A_HANDGREN] > 0)
		{
			g_grenPin = g_t; // pin pulled: fuse is already burning
			Anim("pinpull");
		}
		return;
	}
	if (g_in.fire)
		return;
	// Released: HL1 throw math.
	float pitchDown = -g_view.pitch * 180.0f / kPi;
	float ax = pitchDown < 0 ? -10.0f + pitchDown * ((90.0f - 10.0f) / 90.0f) : -10.0f + pitchDown * ((90.0f + 10.0f) / 90.0f);
	float vel = fminf((90.0f - ax) * 4.0f, 500.0f);
	NJS_VECTOR dir = DirFromAngles(g_view.yaw, -ax * kPi / 180.0f);
	NJS_VECTOR o = AimOrigin() + g_view.fwd * 3.0f;
	Proj& g = Spawn(P_HANDGREN, o, dir * (vel * kHL) + PlayerVel());
	g.fuse = g_grenPin + 3.0f;
	g_ammo[A_HANDGREN]--;
	g_grenPin = 0;
	g_nextPrimary = g_t + 0.5f;
	g_swing = 1.0f;
	Anim(vel < 500.0f ? "throw1" : vel < 1000.0f ? "throw2" : "throw3"); // HL picks by throw speed
	g_vmRedrawAt = g_t + 0.75f;
}

static void Satchel()
{
	auto Throw = [&]() {
		if (!UseAmmo(A_SATCHEL, 1))
			return;
		NJS_VECTOR o = AimOrigin() + g_view.fwd * 3.0f - g_view.up * 2.0f;
		Spawn(P_SATCHEL, o, g_view.fwd * (274.0f * kHL) + PlayerVel());
		g_satchelOut = true;
		g_swing = 1.0f;
		Anim("drop");
	};
	if (g_in.firePressed && g_t >= g_nextPrimary)
	{
		if (g_satchelOut)
		{
			// Detonate every satchel.
			Audio_Play("weapons/c4_beep1.wav", 0.6f);
			Anim("fire");
			for (auto& p : g_proj)
				if (p.type == P_SATCHEL && !p.dead)
				{
					Explode(p.pos + V3(0, 1, 0), 150, 375);
					p.dead = true;
				}
			g_satchelOut = false;
			g_nextPrimary = g_nextSecondary = g_t + 0.5f;
		}
		else
		{
			Throw();
			g_nextPrimary = g_nextSecondary = g_t + 1.0f;
		}
	}
	else if (g_in.altPressed && g_t >= g_nextSecondary)
	{
		Throw();
		g_nextPrimary = g_nextSecondary = g_t + 1.0f;
	}
}

static void Tripmine()
{
	if (!g_in.fire || g_t < g_nextPrimary || g_ammo[A_TRIPMINE] <= 0)
		return;
	NJS_VECTOR o = AimOrigin();
	TraceResult tr = TraceWorld(o, o + g_view.fwd * (128.0f * kHL + 4.0f), 0.2f);
	if (!tr.hit)
	{
		g_nextPrimary = g_t + 0.2f;
		return;
	}
	Proj& m = Spawn(P_TRIPMINE, tr.end, V3(0, 0, 0));
	m.normal = tr.normal;
	g_ammo[A_TRIPMINE]--;
	Audio_Play("weapons/mine_deploy.wav");
	Audio_Play("weapons/mine_charge.wav", 0.7f);
	Anim("place");
	g_vmRedrawAt = g_t + 0.5f;
	g_nextPrimary = g_t + 0.3f;
}

static void Snark()
{
	if (!g_in.fire || g_t < g_nextPrimary || g_ammo[A_SNARK] <= 0)
		return;
	NJS_VECTOR o = AimOrigin() + g_view.fwd * 4.0f - g_view.up * 1.5f;
	Proj& s = Spawn(P_SNARK, o, g_view.fwd * (200.0f * kHL) + PlayerVel());
	s.nextThink = g_t + 0.3f;
	g_ammo[A_SNARK]--;
	static const char* hunt[] = { "squeek/sqk_hunt2.wav", "squeek/sqk_hunt3.wav" };
	Audio_Play(hunt[rand() % 2]);
	Anim("throw");
	g_vmRedrawAt = g_t + 0.6f;
	g_nextPrimary = g_t + 0.3f;
}

// ------------------------------------------------------------------ viewmodel
static const VmDef& WantVm()
{
	return (g_cur == W_SATCHEL && g_satchelOut) ? kVmRadio : kVm[g_cur];
}

static bool VmEmpty() { return (g_cur == W_CROSSBOW || g_cur == W_RPG) && g_clip[g_cur] == 0; }

static void VmDeploy()
{
	const VmDef& v = WantVm();
	g_vmDef = &v;
	g_vmEmpty = VmEmpty();
	g_vmRedrawAt = 0;
	g_vmHaveModel = Viewmodel_Set(v.mdl);
	Viewmodel_SetIdles(g_vmEmpty && v.idlesEmpty ? v.idlesEmpty : v.idles);
	Viewmodel_Play(g_vmEmpty && v.drawEmpty ? v.drawEmpty : v.draw);
}

static void VmFrame()
{
	const VmDef& v = WantVm();
	if (&v != g_vmDef)
	{
		// Satchel <-> detonator swap, once the drop / detonate anim has played out.
		if (!Viewmodel_Busy())
			VmDeploy();
	}
	else if (VmEmpty() != g_vmEmpty)
	{
		g_vmEmpty = !g_vmEmpty;
		Viewmodel_SetIdles(g_vmEmpty && v.idlesEmpty ? v.idlesEmpty : v.idles);
	}
	if (g_vmRedrawAt && g_t >= g_vmRedrawAt)
	{
		g_vmRedrawAt = 0;
		if (g_ammo[kWeap[g_cur].ammo1] > 0)
			Viewmodel_Play(g_vmDef->draw);
	}
	Viewmodel_Frame(dt);
}

// ------------------------------------------------------------------ switching
static bool HasAmmoFor(int w)
{
	if (Removed(w))
		return false;
	const WeapDef& d = kWeap[w];
	if (d.ammo1 == A_NONE)
		return true;
	return g_ammo[d.ammo1] > 0 || (d.clip > 0 && g_clip[w] > 0);
}

static void Holster()
{
	EgonStop();
	g_painting = false;
	g_locks.clear();
	if (g_gaussSound) { Audio_Stop(g_gaussSound); g_gaussSound = 0; }
	g_gaussState = 0;
	g_view.zoomFov = 0;
	g_reloading = false;
	g_sgReloadState = 0;
	if (g_grenPin) // HL1 drops a live grenade if you switch away while cooking
	{
		Proj& g = Spawn(P_HANDGREN, AimOrigin() + g_view.fwd * 2.0f, PlayerVel());
		g.fuse = g_grenPin + 3.0f;
		g_ammo[A_HANDGREN]--;
		g_grenPin = 0;
	}
}

static void Deploy(int w)
{
	if (w == g_cur || Removed(w))
		return;
	Holster();
	g_last = g_cur;
	g_cur = w;
	g_deployEnd = g_t + 0.5f;
	g_nextPrimary = fmaxf(g_nextPrimary, g_deployEnd);
	g_nextSecondary = fmaxf(g_nextSecondary, g_deployEnd);
	g_hudSwitchUntil = g_t + 1.5f;
	if (kWeap[w].drawSound)
		Audio_Play(kWeap[w].drawSound, 0.5f);
	VmDeploy();
}

// HL1 weapon menu. With "Fast weapon switch" off (HL's hud_fastswitch 0, the default)
// the wheel and number keys only move the highlight; clicking fire takes the
// highlighted weapon (and doesn't shoot), and the choice is dropped if the menu
// closes first. With it on, they switch at once.
static int g_pendingWeap = -1;
static bool g_waitFireRelease = false;

static void Choose(int w)
{
	if (g_cfg.fastSwitch)
	{
		g_pendingWeap = -1;
		Deploy(w);
		return;
	}
	g_pendingWeap = w;
	g_hudSwitchUntil = g_t + 3.0f;
	Audio_Play("common/wpn_moveselect.wav", 0.5f);
}

static void SelectSlot(int slot)
{
	// Pressing a slot cycles through the weapons in it (HL1 bucket behaviour).
	int base = g_pendingWeap >= 0 ? g_pendingWeap : g_cur;
	int start = (kWeap[base].slot == slot) ? kWeap[base].pos + 1 : 0;
	for (int k = 0; k < 5; k++)
	{
		int pos = (start + k) % 5;
		for (int w = 0; w < W_COUNT; w++)
			if (kWeap[w].slot == slot && kWeap[w].pos == pos && HasAmmoFor(w))
			{
				Choose(w);
				return;
			}
	}
}

static void Cycle(int dir)
{
	int from = g_pendingWeap >= 0 ? g_pendingWeap : g_cur;
	for (int k = 1; k < W_COUNT; k++)
	{
		int w = (from + dir * k + W_COUNT * 4) % W_COUNT;
		if (HasAmmoFor(w))
		{
			Choose(w);
			return;
		}
	}
}

static void PendingSelectFrame()
{
	if (g_waitFireRelease)
	{
		if (g_in.fire) { g_in.fire = g_in.firePressed = false; }
		else g_waitFireRelease = false;
	}
	if (g_pendingWeap < 0)
		return;
	if (g_t >= g_hudSwitchUntil || !HasAmmoFor(g_pendingWeap))
	{
		g_pendingWeap = -1; // menu closed without a pick
		return;
	}
	if (g_in.firePressed)
	{
		int w = g_pendingWeap;
		g_pendingWeap = -1;
		g_in.fire = g_in.firePressed = false;
		g_waitFireRelease = true;
		Audio_Play("common/wpn_select.wav", 0.5f);
		if (w != g_cur) Deploy(w);
		g_hudSwitchUntil = 0; // HL closes the menu on selection
	}
}

// ------------------------------------------------------------------ public
void Weapons_GetHudInfo(HudInfo& out)
{
	static const char* kSprites[W_COUNT] = {
		"weapon_crowbar", "weapon_9mmhandgun", "weapon_357", "weapon_9mmar", "weapon_shotgun", "weapon_crossbow",
		"weapon_rpg", "weapon_gauss", "weapon_egon", "weapon_hornetgun", "weapon_handgrenade", "weapon_satchel",
		"weapon_tripmine", "weapon_snark",
	};
	out.count = W_COUNT;
	out.cur = g_cur;
	out.sel = g_pendingWeap >= 0 ? g_pendingWeap : g_cur;
	out.listOpen = g_t < g_hudSwitchUntil;
	out.zoomed = g_view.zoomFov > 0;
	for (int w = 0; w < W_COUNT; w++)
	{
		const WeapDef& d = kWeap[w];
		HudWeapon& h = out.w[w];
		h.sprites = kSprites[w];
		h.slot = Removed(w) ? -1 : d.slot - 1; // -1: never listed
		h.pos = d.pos;
		h.clip = d.clip > 0 ? g_clip[w] : -1;
		h.ammo1 = d.ammo1 != A_NONE ? g_ammo[d.ammo1] : -1;
		h.max1 = d.ammo1 != A_NONE ? kMaxAmmo[d.ammo1] : 1;
		h.ammo2 = d.ammo2 != A_NONE ? g_ammo[d.ammo2] : -1;
		h.max2 = d.ammo2 != A_NONE ? kMaxAmmo[d.ammo2] : 1;
		h.hasAmmo = HasAmmoFor(w);
	}
}

void Weapons_Init()
{
	Weapons_Reset();
}

void Weapons_Reset()
{
	Holster();
	for (auto& p : g_proj)
		StopProjectileSound(p);
	g_proj.clear();
	g_parts.clear();
	g_beams.clear();
	// Start with the full arsenal (this is a test build that boots into a stage).
	for (int a = 0; a < A_COUNT; a++)
		g_ammo[a] = kMaxAmmo[a];
	g_ammo[A_9MM] = 150;
	g_ammo[A_URANIUM] = 100;
	g_ammo[A_HORNET] = g_ammo[A_SATCHEL] = g_ammo[A_TRIPMINE] = g_ammo[A_SNARK] = 0; // removed weapons
	for (int w = 0; w < W_COUNT; w++)
		g_clip[w] = kWeap[w].clip > 0 ? kWeap[w].clip : 0;
	g_cur = W_GLOCK;
	g_last = W_CROWBAR;
	g_nextPrimary = g_nextSecondary = g_t + 0.5f;
	g_satchelOut = false;
	g_hudSwitchUntil = g_t + 2.0f;
	VmDeploy();
}

void Weapons_OnRingPickup(int delta)
{
	// Rings double as an ammo pickup for whatever is in your hands.
	const WeapDef& d = kWeap[g_cur];
	Ammo a = d.ammo1 != A_NONE ? d.ammo1 : A_9MM;
	int add = (int)ceilf(kMaxAmmo[a] * 0.04f * delta);
	g_ammo[a] = g_ammo[a] + add > kMaxAmmo[a] ? kMaxAmmo[a] : g_ammo[a] + add;
	if (d.ammo2 != A_NONE && delta >= 5 && g_ammo[d.ammo2] < kMaxAmmo[d.ammo2])
		g_ammo[d.ammo2]++;
	Audio_Play("items/9mmclip1.wav", 0.4f);
}

void Weapons_Frame()
{
	if (g_dbg.noWeapons)
		return;
	if (!FirstPersonActive() || GameState == 16)
	{
		if (!FirstPersonActive())
			Holster();
		for (auto& p : g_proj) // paused: silence in-flight rockets until play resumes
			Audio_SetVolume(p.sound, 0);
		return;
	}
	g_t += dt;
	g_nTargets = CollectTargets(g_targets, 256);
	PlayerVel();

	// Hornets regenerate.
	if (!Removed(W_HORNET) && g_ammo[A_HORNET] < kMaxAmmo[A_HORNET] && g_t >= g_hornetRegen)
	{
		g_ammo[A_HORNET]++;
		g_hornetRegen = g_t + 0.5f;
	}

	if (g_in.lastWeapon)
		g_pendingWeap = -1; // Q switches at once
	if (g_in.selectSlot)
		SelectSlot(g_in.selectSlot);
	if (g_in.cycle)
		Cycle(g_in.cycle);
	PendingSelectFrame();
	if (g_in.lastWeapon && HasAmmoFor(g_last))
		Deploy(g_last);

	if (g_reloading && g_t >= g_reloadEnd)
		FinishReload();
	if (g_in.reloadPressed)
		StartReload();

	if (g_t >= g_deployEnd && !g_reloading)
	{
		switch (g_cur)
		{
		case W_CROWBAR: Crowbar(); break;
		case W_GLOCK: Glock(); break;
		case W_PYTHON: Python(); break;
		case W_MP5: MP5(); break;
		case W_SHOTGUN: Shotgun(); break;
		case W_CROSSBOW: Crossbow(); break;
		case W_RPG: RPG(); break;
		case W_GAUSS: Gauss(); break;
		case W_EGON: Egon(); break;
		case W_HORNET: Hornet(); break;
		case W_HANDGREN: HandGrenade(); break;
		case W_SATCHEL: Satchel(); break;
		case W_TRIPMINE: Tripmine(); break;
		case W_SNARK: Snark(); break;
		}
	}

	// Auto-switch away from exhausted throwables (HL1 does this).
	if ((g_cur == W_HANDGREN || g_cur == W_TRIPMINE || g_cur == W_SNARK) && g_ammo[kWeap[g_cur].ammo1] == 0 && g_grenPin == 0)
		Deploy(W_GLOCK);
	if (g_cur == W_SATCHEL && g_ammo[A_SATCHEL] == 0 && !g_satchelOut)
		Deploy(W_GLOCK);
	if (g_satchelOut)
	{
		bool any = false;
		for (auto& p : g_proj) if (p.type == P_SATCHEL) any = true;
		g_satchelOut = any;
	}

	// RPG laser dot.
	g_laserDotValid = false;
	if (g_cur == W_RPG && g_rpgLaser)
	{
		NJS_VECTOR o = AimOrigin();
		TraceResult tr = TraceWorld(o, o + g_view.fwd * (8192.0f * kHL), 0.2f);
		g_laserDot = tr.end;
		g_laserDotValid = true;
	}

	UpdateProjectiles();
	VmFrame();

	for (auto& p : g_parts)
	{
		p.life -= dt;
		if (p.grav) p.vel.y -= 0.05f;
		p.pos = p.pos + p.vel;
	}
	for (auto& b : g_beams)
		b.life -= dt;
	size_t w = 0;
	for (size_t i = 0; i < g_parts.size(); i++) if (g_parts[i].life > 0) g_parts[w++] = g_parts[i];
	g_parts.resize(w);
	w = 0;
	for (size_t i = 0; i < g_beams.size(); i++) if (g_beams[i].life > 0) g_beams[w++] = g_beams[i];
	g_beams.resize(w);

	g_kick = fmaxf(0, g_kick - dt * 6.0f);
	g_swing = fmaxf(0, g_swing - dt * 4.0f);
}

// ------------------------------------------------------------------ drawing
static uint32_t Fade(uint32_t argb, float f)
{
	uint32_t a = (uint32_t)((argb >> 24) * fminf(fmaxf(f, 0), 1));
	return (a << 24) | (argb & 0xFFFFFF);
}

static void DrawViewmodel()
{
	const NJS_VECTOR& F = g_view.fwd;
	const NJS_VECTOR& R = g_view.right;
	const NJS_VECTOR& U = g_view.up;
	float speed = Len(PlayerVel());
	float bob = sinf(g_t * 9.0f) * fminf(speed / 200.0f, 1.0f) * 0.15f;
	float deploy = fmaxf(0, (g_deployEnd - g_t) / 0.5f);
	float reload = g_reloading ? sinf(fminf((kWeap[g_cur].reloadTime - (g_reloadEnd - g_t)) / kWeap[g_cur].reloadTime, 1.0f) * kPi) : 0;
	if (g_view.zoomFov > 0)
		return; // scoped: HL's crossbow model would fill the screen
	if (g_vmHaveModel)
	{
		// HL1 V_CalcBob (cl_bob 0.01, cl_bobcycle 0.8, cl_bobup 0.5) on horizontal speed in HL units.
		NJS_VECTOR v = PlayerVel();
		float hs = sqrtf(v.x * v.x + v.z * v.z) / kHL;
		float cyc = fmodf(g_t, 0.8f) / 0.8f;
		cyc = cyc < 0.5f ? kPi * cyc / 0.5f : kPi + kPi * (cyc - 0.5f) / 0.5f;
		float hb = hs * 0.01f;
		hb = fminf(fmaxf(hb * 0.3f + hb * 0.7f * sinf(cyc), -7.0f), 4.0f);
		bool flash = g_cur == W_GLOCK || g_cur == W_PYTHON || g_cur == W_MP5 || g_cur == W_SHOTGUN;
		if (Viewmodel_Draw(hb * 0.4f, 0, flash ? g_muzzleFrames : 0, 0xE0FFC060))
		{
			if (g_muzzleFrames > 0) g_muzzleFrames--;
			return;
		}
	}
	NJS_VECTOR base = g_view.eye + F * (7.0f - g_kick * 0.6f) + R * (2.6f + bob) - U * (2.6f + deploy * 3.0f + reload * 1.5f + fabsf(bob) * 0.5f);
	NJS_VECTOR tip = base;
	auto Box = [&](float f, float r, float u, float lf, float lr, float lu, uint32_t c) {
		Draw_Box(base + F * f + R * r + U * u, F * lf, R * lr, U * lu, c);
	};
	const uint32_t metal = 0xFF505860, dark = 0xFF2A2E33, wood = 0xFF6B4A2E, orange = 0xFFE07020, green = 0xFF4E7A3A;
	switch (g_cur)
	{
	case W_CROWBAR:
	{
		float s = g_swing;
		NJS_VECTOR b = base + R * (-s * 2.0f) + F * (s * 1.5f) + U * (s * 1.0f);
		NJS_VECTOR a = b + F * 4.5f + U * (2.5f - s * 3.0f) + R * (-0.8f - s * 1.5f);
		NJS_VECTOR mid = (a + b) * 0.5f;
		NJS_VECTOR ax = (a - b) * 0.5f;
		Draw_Box(mid, ax, R * 0.18f, U * 0.18f, 0xFFB02020);
		Draw_Box(a + U * -0.4f, U * 0.5f, R * 0.18f, F * 0.18f, 0xFFB02020);
		break;
	}
	case W_GLOCK: Box(0, 0, 0, 1.4f, 0.25f, 0.3f, dark); Box(-0.8f, 0, -0.6f, 0.3f, 0.22f, 0.6f, dark); tip = base + F * 1.5f; break;
	case W_PYTHON: Box(0.4f, 0, 0, 1.8f, 0.22f, 0.25f, metal); Box(-0.3f, 0, 0, 0.45f, 0.35f, 0.35f, metal); Box(-1.1f, 0, -0.7f, 0.35f, 0.25f, 0.7f, wood); tip = base + F * 2.3f; break;
	case W_MP5: Box(0, 0, 0, 2.2f, 0.3f, 0.4f, dark); Box(0.6f, 0, -0.9f, 0.25f, 0.2f, 0.7f, dark); Box(2.4f, 0, 0, 0.6f, 0.15f, 0.15f, metal); Box(-1.0f, 0, -0.7f, 0.3f, 0.25f, 0.6f, dark); tip = base + F * 3.0f; break;
	case W_SHOTGUN: Box(0.4f, 0, 0.1f, 3.0f, 0.18f, 0.18f, metal); Box(0.6f, 0, -0.35f, 1.2f, 0.25f, 0.22f, wood); Box(-1.6f, 0, -0.3f, 0.9f, 0.28f, 0.45f, wood); tip = base + F * 3.4f; break;
	case W_CROSSBOW:
		Box(0, 0, 0, 2.6f, 0.25f, 0.3f, wood);
		Box(1.8f, 0, 0.2f, 0.15f, 2.2f, 0.12f, dark);
		Draw_Line(base + F * 1.8f + R * 2.2f + U * 0.2f, base + F * (0.6f - g_kick) + U * 0.3f, 0xFFDDDDDD);
		Draw_Line(base + F * 1.8f - R * 2.2f + U * 0.2f, base + F * (0.6f - g_kick) + U * 0.3f, 0xFFDDDDDD);
		if (g_clip[W_CROSSBOW] > 0) Box(1.2f, 0, 0.42f, 1.5f, 0.06f, 0.06f, 0xFFC0A060);
		tip = base + F * 2.6f;
		break;
	case W_RPG: Box(0.5f, -0.5f, 1.0f, 3.6f, 0.65f, 0.65f, green); Box(0, -0.5f, 0.1f, 0.3f, 0.2f, 0.6f, dark); tip = base + F * 4.0f + U * 1.0f; break;
	case W_GAUSS:
	{
		Box(0, 0, 0, 2.2f, 0.7f, 0.6f, metal);
		float glow = g_gaussState ? fminf((g_t - g_gaussStart) / 4.0f, 1.0f) : 0;
		uint32_t coil = 0xFF000000 | ((uint32_t)(0x80 + 0x7F * glow) << 16) | ((uint32_t)(0x40 + 0x60 * glow) << 8) | 0x10;
		Box(0.4f, 0, 0.75f, 1.2f, 0.25f, 0.15f, coil);
		Box(2.5f, 0, 0, 0.4f, 0.3f, 0.3f, orange);
		tip = base + F * 2.9f;
		break;
	}
	case W_EGON: Box(-0.4f, 0, -0.2f, 2.0f, 0.9f, 0.9f, 0xFF5A5F70); Box(1.9f, 0, 0.1f, 0.9f, 0.3f, 0.3f, metal); Box(0.2f, 0, 0.95f, 1.0f, 0.2f, 0.1f, 0xFF6060FF); tip = base + F * 2.8f; break;
	case W_HORNET: Box(0, 0, 0, 1.8f, 0.7f, 0.6f, green); Box(1.6f, 0, 0.1f, 0.5f, 0.45f, 0.4f, 0xFF7A9A40); Box(-0.2f, 0.6f, 0.4f, 0.6f, 0.3f, 0.3f, 0xFF3A5A2A); tip = base + F * 2.1f; break;
	case W_HANDGREN:
		if (g_ammo[A_HANDGREN] > 0 && g_swing <= 0.2f)
			Box(0.5f, 0, g_grenPin ? 0.8f : 0, 0.45f, 0.45f, 0.55f, 0xFF3D4A2E);
		break;
	case W_SATCHEL:
		if (g_satchelOut) { Box(0, 0, 0, 0.7f, 0.5f, 0.25f, dark); Box(0.3f, 0, 0.4f, 0.05f, 0.05f, 0.5f, metal); }
		else if (g_ammo[A_SATCHEL] > 0 && g_swing <= 0.2f) Box(0.5f, 0, 0, 0.8f, 0.6f, 0.4f, 0xFF6A5A3A);
		break;
	case W_TRIPMINE: if (g_ammo[A_TRIPMINE] > 0) Box(0.8f, 0, 0, 0.3f, 0.6f, 0.8f, 0xFF4A6A8A); break;
	case W_SNARK: if (g_ammo[A_SNARK] > 0) Box(0.8f, 0, 0, 0.6f, 0.45f, 0.4f, 0xFFA03030); break;
	}

	if (g_muzzleFrames > 0)
	{
		g_muzzleFrames--;
		uint32_t c = (g_cur == W_GAUSS) ? 0xC0FFC060 : 0xE0FFE070;
		float s = 0.8f + Frand(0, 0.5f);
		Draw_Tri(tip + R * s, tip - R * s, tip + F * (s * 1.5f), c);
		Draw_Tri(tip + U * s, tip - U * s, tip + F * (s * 1.5f), c);
	}
}

void Weapons_Draw()
{
	if (!FirstPersonActive())
		return;

	// Projectiles
	for (auto& p : g_proj)
	{
		NJS_VECTOR d = Len(p.vel) > 1e-3f ? Norm(p.vel) : V3(0, 0, 1);
		NJS_VECTOR side = Norm(Cross(d, V3(0, 1, 0)));
		if (Len(side) < 0.1f) side = V3(1, 0, 0);
		NJS_VECTOR up = Cross(side, d);
		switch (p.type)
		{
		case P_ARGREN:
		case P_HANDGREN:
		{
			// HL1's thrown/launched grenade model, tumbling end over end; a grey ball if it's missing.
			NJS_VECTOR f = p.heading, u = V3(0, 1, 0);
			float c = cosf(p.spin), s = sinf(p.spin);
			NJS_VECTOR tf = f * c + u * s, tu = u * c - f * s;
			if (!Fx_Model("grenade", p.pos, tf, tu, kHL))
				Fx_Sphere(p.pos, 0.5f, 0xFF6E716A);
			break;
		}
		case P_ROCKET:
		{
			// rpgrocket.mdl has its nose at the origin and the body along -x.
			if (!Fx_Model("rpgrocket", p.pos, d, up, kHL))
				Fx_Sphere(p.pos - d * 0.6f, 0.55f, 0xFF8A8A80);
			if (RocketLit(p))
			{
				NJS_VECTOR tail = p.pos - d * (14.5f * kHL);
				Fx_Line(tail, tail - d * (1.6f + Frand(0, 1.0f)), 0.7f, 0xFFFFA030, true, true);
				Fx_Sprite(tail, 0.9f + Frand(0, 0.3f), 0xC0FF9020);
				Fx_Sprite(tail, 0.35f, 0xFFFFF0C0);
			}
			break;
		}
		case P_BOLT: Draw_Line(p.pos - d * 2.0f, p.pos + d * 0.2f, 0xFFC0A060); break;
		case P_HORNET:
		case P_HORNET_FAST: Draw_Box(p.pos, d * 0.35f, side * 0.15f, up * 0.15f, 0xFFE0C020); break;
		case P_SATCHEL: Draw_Box(p.pos + V3(0, 0.3f, 0), V3(0.7f, 0, 0), V3(0, 0.3f, 0), V3(0, 0, 0.5f), 0xFF6A5A3A); break;
		case P_SNARK:
		{
			NJS_VECTOR h = Norm(V3(p.vel.x, 0, p.vel.z));
			if (Len(h) < 0.1f) h = V3(0, 0, 1);
			NJS_VECTOR s = Cross(h, V3(0, 1, 0));
			Draw_Box(p.pos + V3(0, 0.4f, 0), h * 0.5f, V3(0, 0.35f, 0), s * 0.4f, 0xFFA03030);
			Draw_Box(p.pos + V3(0, 0.6f, 0) + h * 0.45f, h * 0.15f, V3(0, 0.12f, 0), s * 0.3f, 0xFF30E030);
			break;
		}
		case P_TRIPMINE:
		{
			NJS_VECTOR n = p.normal;
			NJS_VECTOR s = Norm(Cross(n, fabsf(n.y) > 0.9f ? V3(1, 0, 0) : V3(0, 1, 0)));
			NJS_VECTOR u = Cross(s, n);
			Draw_Box(p.pos + n * 0.3f, n * 0.3f, s * 0.6f, u * 0.8f, 0xFF4A6A8A);
			if (p.armed)
				Draw_Line(p.pos + n * 0.6f, p.beamEnd, 0x9000D0FF);
			break;
		}
		}
	}

	for (auto& p : g_parts)
	{
		float f = p.life / p.maxLife;
		if (p.puff)
			Fx_Sprite(p.pos, p.width * (2.0f - f), Fade(p.color, f), false); // smoke grows as it fades
		else if (p.width > 0)
			Fx_Line(p.pos, p.pos - p.vel * p.len, p.width, Fade(p.color, f));
		else
			Draw_Line(p.pos, p.pos - p.vel * p.len, Fade(p.color, f));
	}

	for (auto& b : g_beams)
	{
		float f = b.life / b.maxLife;
		if (b.style == 2 || b.style == 3)
		{
			// Gluon beam: a wobbling multi-segment line.
			NJS_VECTOR d = b.b - b.a;
			NJS_VECTOR s = Norm(Cross(d, V3(0, 1, 0)));
			NJS_VECTOR u = Norm(Cross(s, d));
			NJS_VECTOR prev = b.a;
			const int segs = 16;
			for (int i = 1; i <= segs; i++)
			{
				float k = (float)i / segs;
				float amp = (b.style == 2 ? 1.2f : 0.4f) * sinf(k * kPi);
				NJS_VECTOR pt = b.a + d * k + s * (sinf(g_t * 30.0f + k * 12.0f) * amp) + u * (cosf(g_t * 23.0f + k * 9.0f) * amp);
				if (i == segs) pt = b.b;
				Fx_Line(prev, pt, b.width, b.color, true, true);
				prev = pt;
			}
			if (b.style == 2)
				Fx_Sprite(b.b, 1.6f + Frand(0, 0.4f), Fade(b.color, 0.7f)); // glow where it lands
		}
		else if (b.style == 1)
		{
			// Tau beam: a wide soft glow around a bright core.
			Fx_Line(b.a, b.b, b.width * 3.0f, Fade(b.color, f * 0.45f), true, true);
			Fx_Line(b.a, b.b, b.width, Fade(b.color, f), true, true);
			Fx_Sprite(b.b, b.width * 4.0f, Fade(b.color, f * 0.8f));
		}
		else
			Draw_Line(b.a, b.b, Fade(b.color, f));
	}

	// Lock-on reticles: red brackets while painting, orange on targets with a rocket on the way.
	auto Reticle = [&](task* tp, uint32_t col, float scale) {
		const Target* t = FindTarget(tp);
		if (!t)
			return;
		NJS_VECTOR R = g_view.right, U = g_view.up;
		float r = (t->radius + 1.0f) * scale, k = r * 0.45f, w = 0.04f * Len(t->center - g_view.eye) / 10.0f + 0.08f;
		NJS_VECTOR c = t->center;
		for (int sx = -1; sx <= 1; sx += 2)
			for (int sy = -1; sy <= 1; sy += 2)
			{
				NJS_VECTOR corner = c + R * (r * sx) + U * (r * sy);
				Fx_Line(corner, corner - R * (k * sx), w, col, true);
				Fx_Line(corner, corner - U * (k * sy), w, col, true);
			}
	};
	for (size_t i = 0; i < g_locks.size(); i++)
		Reticle(g_locks[i], 0xFFFF3020, 1.0f + 0.15f * sinf(g_t * 12.0f + i));
	for (auto& p : g_proj)
		if (p.type == P_ROCKET && p.target)
			Reticle(p.target, 0xFFFFA020, 1.0f);

	if (g_laserDotValid)
	{
		NJS_VECTOR c = g_laserDot - g_view.fwd * 0.5f;
		Draw_Tri(c + g_view.right * 0.6f, c - g_view.right * 0.6f, c + g_view.up * 0.6f, 0xFFFF2020);
		Draw_Tri(c + g_view.right * 0.6f, c - g_view.right * 0.6f, c - g_view.up * 0.6f, 0xFFFF2020);
	}

	DrawViewmodel();
	Fx_Capture(); // drawn at scene end by Fx_Flush (mod.cpp OnRenderSceneEnd)
}

// Fallback text HUD, used when the HL HUD sprites aren't available.
void Weapons_DrawHud()
{
	if (!FirstPersonActive() || GameState == 16 || Hud_Ready())
		return;
	SetDebugFontSize(16);
	int cols = HorizontalResolution / 16;
	int rows = VerticalResolution / 16;
	const uint32_t hud = 0xFFFFA000; // HL1 amber

	// Crosshair
	if (g_view.zoomFov > 0)
	{
		Draw_Text(cols / 2 - 3, rows / 2, hud, "-- + --");
	}
	else
		Draw_Text(cols / 2, rows / 2, hud, "+");

	const WeapDef& d = kWeap[g_cur];
	if (d.ammo1 != A_NONE)
	{
		if (d.clip > 0)
			Draw_Text(cols - 16, rows - 3, hud, "%3d | %3d", g_clip[g_cur], g_ammo[d.ammo1]);
		else
			Draw_Text(cols - 10, rows - 3, hud, "%3d", g_ammo[d.ammo1]);
	}
	if (d.ammo2 != A_NONE)
		Draw_Text(cols - 6, rows - 5, hud, "%2d", g_ammo[d.ammo2]);
	if (g_cur == W_RPG)
		Draw_Text(cols - 16, rows - 5, hud, g_rpgLaser ? "LASER ON" : "LASER OFF");
	if (g_cur == W_GAUSS && g_gaussState)
		Draw_Text(cols / 2 - 4, rows / 2 + 2, hud, "[%-8.*s]", (int)fminf((g_t - g_gaussStart) / 0.5f, 8.0f), "########");

	if (g_t < g_hudSwitchUntil)
	{
		// HL1 bucket list
		for (int slot = 1; slot <= 5; slot++)
		{
			int row = 2;
			Draw_Text(2 + (slot - 1) * 12, 1, hud, "[%d]", slot);
			for (int w = 0; w < W_COUNT; w++)
				if (kWeap[w].slot == slot && !Removed(w))
				{
					uint32_t c = w == (g_pendingWeap >= 0 ? g_pendingWeap : g_cur) ? 0xFFFFFFFF : (HasAmmoFor(w) ? hud : 0xFF805000);
					Draw_Text(2 + (slot - 1) * 12, row + kWeap[w].pos, c, "%.11s", kWeap[w].name);
				}
		}
	}
	else
		Draw_Text(2, rows - 3, hud, "%s", d.name);
}
