# SADX reverse-engineering notes

What we've learned about `sonic.exe` (the 2004 PC build that the SADX Steam conversion installs)
while building this mod. All addresses are virtual addresses in `sonic.exe`. Each note says whether it
was **confirmed** (read from the disassembly or checked in-game) or **assumed** (inferred, not yet
checked in-game).

Start with the mod loader headers (`third_party/sadx-mod-loader/SADXModLoader/include`). They already
name thousands of functions and variables. This file only covers things the headers don't say, or
gets wrong.

## Tooling

- `tools/disasm.sh` writes the whole disassembly of `.text` to
  `build/sonic.asm` (Intel syntax, about 55 MB). After that, `grep` and `awk` are enough for most questions:
  - Who calls X: `grep -n "call   0x41caf0" build/sonic.asm`
  - Dump a function: `awk '/^  4ce030:/,/^  4ce0f0:/' build/sonic.asm`
- Reading data from the exe: `.data` starts at VA `0x892000`, which is file offset `0x492000`, so
  `file_offset = va - 0x892000 + 0x492000`. `.rdata` starts at VA `0x7DB000`, file offset `0x3DB000`.
  `tools/readdata.py <hex va> <bytes>` prints a hex dump.
- Crashes in our DLL: the mod loader writes `CrashDump/<date>/*.dmp` + `*_extra_info_*.txt` in the game folder.
  Get the module base from the dump's module list, compute `RVA = crash_addr - base`, then disassemble
  `build/FreemanSADX.dll` at `0x10000000 + RVA` (preferred base). `build.sh` also writes `build/FreemanSADX.map`.
- Calling convention: almost everything is `__cdecl`, with arguments pushed right to left. So in
  `push A; push B; push C; push D; call f` the last value pushed (D) is the **first** argument.

## Collision (CCL) and damage

- **`colliwk::id` is the collision list id**, the 4th argument of `CCL_Init(tp, info, nbInfo, id)`
  (0x41CAF0). *Confirmed:* `CCL_Init` stores `(Uint8)arg4` into `cwp->id`, and ids 2, 3 and 7 also
  get flag `0x40`.
  - `0` = player (`CCL_IsHitPlayerEx` 0x41C6E0 checks `hit_twp->cwp->id == 0`). *Confirmed.*
  - `1` = bullet / projectile that hurts enemies (`CCL_IsHitBulletEx` 0x41C750 checks `id == 1`). *Confirmed.*
  - `2` / `3` = enemies, bosses, item boxes and most breakables; the only lists Gamma's lock-on searches.
    *Confirmed from the `CCL_Init` calls* (Kiki, Leon, Spinner and other `Enemy*` constructors pass 3, item boxes 2).
  - `4` = general scenery, *not* enemies: checkpoint (0x44F540), OHasie bridge posts (0x4E13E0), doors, lifts, fire.
    Treating it as "enemy" caused the invisible walls bullets hit in v0.x (seen in the DebugKeys readout). A few
    breakables use it too; `world.cpp` `ShootableId` lists the ones bullets may hit.
- **`EnemyCheckDamage(twp, ewp)`** (0x4CE030), *confirmed from disassembly*:
  - If `twp->flag & 4` (the collision system has registered a hit) **and**
    (`CCL_IsHitPlayer(twp)` or `CCL_IsHitBullet(twp)`), the enemy is damaged.
  - Otherwise it returns `CheckItemExplosion(&twp->pos)` (0x4C0550), i.e. the enemy is inside an item-box bomb.
  - So spawning a short-lived task with an id-1 collision sphere that overlaps an enemy kills it through
    the game's own death path (explosion, score). `world.cpp` `SpawnKillSphere` does exactly this. Gamma's time
    bonus is *not* part of that path; see the next point.
- **Gamma's time bonus comes from a swapped-in destructor**, *confirmed from disassembly*: `GammaTargetThing`
  (0x4C4A90) calls `usercall 0x4C4850(count@eax, colliwk** list@ecx)` on the CCL entry lists at 0x3B240F8 and
  0x3B26E48 (counts: words at 0x3B2746C / 0x3B27C88). For each enemy there (needs `mwp`, skips info `damage & 0xC == 0xC`)
  it stores the old `dest` in `mwp+0x44` and sets `dest = 0x4C47E0`. When the enemy is freed, 0x4C47E0 checks
  `mwp+0x4F & 0x10` (set by `EnemyCheckDamage` on any player/bullet hit) and the CCL attr bit 0x800000, then calls
  0x4A0170 (adds the kill to the `E102_TimeAddHud` tally, which calls `AddSeconds`) and the old destructor.
  The mod replaces Gamma's lock-on, so that tagging never ran and kills gave no time; `world.cpp` now runs the same
  call from its own task in list 6. *Confirmed in-game.*
- **The "+N" tally (`E102_TimeAddHud`, 0x49FF10)**, *confirmed from disassembly*: twp+0xC = pending kills (lock-on shots in
  flight), twp+0xD = kills to count. Each counted kill adds `min(step+1, 5)` seconds (1, 2, 3, 4, 5, 5, ...). The tally closes
  ~15 frames after a kill when nothing is pending, or after an idle timeout (awp+8 frames, reset per kill, `cmp eax, 300` at
  0x49FFAB); on closing, still-pending kills are paid as extra steps (up to 6). The mod keeps one phantom pending kill per tally
  and raises the timeout so kill streaks combo (`world.cpp` `KeepComboOpen`).
- **Gamma's bullet CCL_INFO** at `0x91BA7C` (used by `CCL_Init(..., 1, 1)` at 0x47170B), *confirmed bytes*:
  `kind 0, form 0 (sphere), push 0xF0, damage 0x4E, attr 0x400, center (2,-1,0), radius 5`.
  We copy it as our bullet template, with damage 0x4F. Other id-1 infos with different damage bytes:
  `0x927D18` (0x4D), `0x98201C` (0xCF), `0x9BF260` (0x42).
- **`CCL_INFO::damage`**, *confirmed from disassembly of 0x418DE0*: bits 0-1 = attack, bits 2-3 = defence, bits 5-7 = which
  lists it can damage (0x20 = id 0/player, 0x40 = ids 2/3, 0x80 = ids 4/5; table at 0x90E3C8). A hit sets `twp->flag & 4`
  only if attack > the target's defence. Defence 3 = invincible.
- **E-103 (0x4E7E90)**: health is a float at awp+0x38, starting at 5; each hit (`twp->flag & 4`, 0x4E6790) takes 1. Its defence
  is 2 (3 while invincible), so attack-2 bullets touched it (`flag & 8`) without hurting it (*confirmed in-game*; attack 3 damages it).
- To list possible hit targets, walk `ObjectListThing[0..7]` (0x3ABDBC4, the task list heads),
  following `next` and `ctp` (children). Keep tasks that have `twp->cwp` with an id other than 0 or 1.
  *Assumed:* this works, but the in-game hit rate hasn't been checked.
- **`twp->cwp` is not always a real colliwk.** *Confirmed by crash (v0.1):* Final Egg robots spawn helper tasks
  when they notice the player, and reading `cwp->info` on those faulted. A real colliwk has
  `cwp->mytask == owning task` (CCL_Init writes it at +0x9C). Check that, sanity-check `nbInfo`, and wrap the
  reads in SEH (`world.cpp` `EvalTarget`).

- **Lock-on-only targets (E-105 Zeta, Hot Shelter)**, *confirmed from disassembly*: Zeta's part loop (0x5A40B0) only
  takes a hit when `twp->flag & 4`, `cwp->hit_cwp->id == 1`, the part's enemywk+0x40 (its lock-on marker task) is set,
  and the hitting task's `twp+0x10` (`taskwk::value`, not `ang`, which starts at 0x14) equals that marker (0x4CEFD0 reads it). Gamma's lock-on (GammaTargetThing, state at
  0x4C4AB9) picks targets from the id-2/id-3 CCL lists (EntryColliList jump table 0x41C4B0: id 2 -> 0x3B240F8,
  id 3 -> 0x3B26E48) and creates a marker task (exec 0x4CF090, 0x34-byte awp); 0x4CEFE0 releases it.
  The mod gives each kill a stand-in marker and stamps it into its kill spheres (`world.cpp` `LockMarkerFor`).
  *Confirmed in-game.*
  - Zeta's body (0x5A48E0, collision 0x18734E8) has defence 3 all the time. The damage goes to eight gun pods
    (collision 0x1873570, defence 2, radius 8), listed in the body's awp+0x98, 0x48 bytes each: +0 state (5 = destroyed),
    +4 task, +0x28 position, +0x34 inner position. They are tasks with a **null exec**, so a target search that skips
    those never finds them. Only pods facing the player are entered in the CCL lists. Each destroyed pod takes 0.5 of the
    boss's 4.0 health (awp+0).
  - A pod only checks `cwp->hit_cwp`, so overlapping bullets meant for different pods can cancel each other.

## Camera

- **Angle convention** (from `CamcontSetCameraLOOKAT` 0x435C70), *confirmed from disassembly*:
  - `ang.y = atan2(cam.x - tgt.x, cam.z - tgt.z)` measures the *back* vector, so
    forward = `(-sin y·cos x, sin x, -cos y·cos x)`.
  - `ang.x = atan2(tgt.y - cam.y, horizontal_dist)`, so **positive pitch looks up**.
  - Angles are BAMS: `0x10000` = 360°.
- **The view is built inside the camera exec, not at display time.** *Confirmed in-game (v0.1
  showed the stock camera) and from disassembly.* `usercall SetCameraView(taskwk* twp@<eax>)` at
  **0x435600** does njPushMatrix, rotate Y by `ang.y`, X by `ang.x`, Z by `-ang.z`, and writes
  `View` (0x3AAD0A0) from `twp->pos` + a shake offset at 0x3B2CB70. `Camera` exec (0x438090) calls it
  at 0x438140 / 0x4381E8 with `eax = camera twp`. If `Camera_Mode` (0x3B2C6C4) != 0 it plays a
  scripted camera action instead.
  So writing `camera_twp` after exec is not enough: call 0x435600 yourself afterwards (see `camera.cpp`).
- `IsEventCamera` (0x436520) is true when the camera type byte 0x3B2CAE0 is 2; the current mode
  (`CAMMD_*`) is the byte at 0x3B2CADE. Bosses use event cameras during play: E-103 calls
  `CameraSetEventCamera` (0x437BF0) with 0x34 then 0x38 (*confirmed in-game*). The mod stays in
  first person for those two modes.
- The current camera function is the pointer at 0x3B2CAE4. Cameras set by function (`CameraSetEventCameraFunc`, 0x437D20)
  have mode 0xFF, so the pointer is what tells them apart. `PathCamera1` (0x4653E0) is one used during play: 0x4BBD7C
  starts it when the player enters the box around a camera path and ends it when they leave (*seen in camera.log* near the
  start of Red Mountain, with controls on). The mod stays in first person for it too.
- Player control: byte 0x909FB0 (0 after `PadReadOff`), per player 0x909FB4.
- `CameraDisplay` (0x4370F0) is a 5-byte `jmp 0x436CD0`. 0x436CD0 is the underwater-filter /
  nearby-geometry check, **not** the view setup.
- If you overwrite `camera_twp->pos/ang` every frame, the stock camera starts its next update from your
  values (so it drifts and follows the player's facing). Save the stock values after exec and restore them
  before the next exec so its smoothing stays on its own track.
- The stock right-stick camera rotates at a fixed speed ("binary" feel), and its vertical direction
  is the opposite of what an FPS player expects. Keep this in mind when the stock camera is still
  visible.
- Converting player facing to camera yaw: a player's forward is `(cos θ, 0, -sin θ)` for `ang.y = θ`,
  so `camera yaw = θ - 0x4000`. *Assumed.*

## Booting straight into a stage

These are the same patches the mod loader's TestSpawn (`-l -a -c`) applies (see `testspawn.cpp` in the loader):
- Set `CurrentLevel`, `CurrentAct`, `CurrentCharacter`.
- NOP 5 bytes at `0x415007` so `CurrentCharacter` isn't overwritten at startup.
- `WriteJump(LoadPlayerMotionData, 0x5034A0)`.
- Write a `GameModes` value at `0x40C10C` (`GameModes_Trial` skips the menus).

Gamma's acts: Final Egg 2, Emerald Coast 2, Windy Valley 0, Red Mountain 1, Hot Shelter 2. *Assumed.*

## Input

- `perG[0]` (`PDS_PERIPHERAL`, 0x3B0E7F0) is the controller state that game logic reads, but `Control` (0x40FDC0) rebuilds it
  each frame by copying `*per[0]` (`ControllerPointers`, 0x3B0E77C; the raw pad the mod loader's input writes) and then
  calls `WriteAnalogs`. The loader's `OnInput` runs *before* `Control`, so edit `*per[0]` there; edits to `perG` are
  overwritten (and reading `perG` there gives last frame's input). *Confirmed from disassembly.*
- The loader's built-in input maps keys to pad buttons itself (`mods/.modloader/extlib/SDL2/SDLconfig.ini`, `[Keyboard]`,
  defaults in its `SDL2.cpp`: arrows = left stick, X = A, Z = B, A = X, S = Y, Q = LT, W = RT, Enter = Start). The game's
  own keyboard settings don't apply under it. `mod.cpp` cancels whatever the loader bound to our keys and adds WASD/Space.
- `WindowHandle` (0x3D0FD30) is the render window. Raw input (`WM_INPUT`) gave no mouse look in v0.1. Likely cause: other
  input mods re-register the process-wide raw mouse device, and the cursor was clipped to a 1px rect. We now read the cursor
  offset from the window centre each frame and re-centre it; the window subclass only handles `WM_MOUSEWHEEL`.

## Player display has gameplay side effects

- **Don't skip `E102Display` (0x47FD50).** *Confirmed in-game:* with it skipped, rings, springs and other objects stopped
  reacting to Gamma (his colliwk registered but never got hits). Besides drawing, it writes gameplay state, notably
  `pwp->p.height` (playerwk+0x110) = head bone (`GetMMMatrix(0x36)`) height + 15.0 (0x91C658), at 0x48062D. Gamma's first two
  CCL entries (0x91C5B8) are `CI_FORM_PERSON`, which presumably uses that height. `E102` init (0x483592) seeds it with 21.0 in
  action stages and 10.0 in levels 0x1F-0x28 (apart from 0x23/0x24). It also updates cannon aim vectors and timers. *Confirmed from disassembly.*
- `camera.cpp` runs it every frame with `D3DRS_COLORWRITEENABLE` = 0 and `D3DRS_ZENABLE` = FALSE (the game never sets either),
  and drops `late_DrawObject` (0x407B70) calls made during it, so nothing reaches the screen.
- Developer > DebugKeys (F5-F8) switches parts of the mod off at runtime and shows Gamma's collision state; that's how this was found.

## Direct3D

- The game's `IDirect3DDevice8*` is at **0x3D128B0** (the mod loader's `direct3d.h` names it `Direct3D_Device`). *Confirmed.*
- Our toolchain has no `d3d8.h`, so `studio.cpp` calls the vtable by index. The indices match the game's own calls in
  `sonic.asm`: `+0x94` SetTransform, `+0xC8` SetRenderState (141 call sites), `+0xF4` SetTexture, `+0xFC` SetTextureStageState,
  `+0x120` DrawPrimitiveUP, `+0x130` SetVertexShader. *Confirmed from disassembly.*
- The viewmodel is drawn from `E102Display` in view space with its own projection and a viewport depth range of 0..0.05,
  so it always sits in front of the world. Every state it touches is saved first and restored afterwards. *Assumed; needs in-game check.*

## HUD

- `HudDisplayRingTimeLife` (0x425CD0) draws rings/time/lives and writes no game state. *Confirmed from disassembly.*
  `HudDisplayRingTimeLife_Check` (0x425F90) calls it, then copies `HideHud` into flags 0x3B0F150 / 0x3B0EF49, which
  plenty of other code reads, so hook the drawing routine and not the check. `HudDisplayScoreOrTimer` (0x427F50) only reads state.
- Gamma's countdown lives in `TimeMinutes`/`TimeSeconds`/`TimeFrames` and is ticked by code around 0x425FF0-0x426134, separate
  from the HUD drawers. *Confirmed from disassembly.*
- The mod loader calls an exported `OnRenderSceneEnd` just before EndScene; `hud.cpp` draws there so the HUD sits over everything.

## Geometry traces

- **Collision list** (filled by `ListGroundForCollision` 0x43ACD0), *confirmed from disassembly of 0x439620*: count is a
  short at 0x3B32724, entries are 12 bytes at 0x3B2F720 (`+0` ColFlags, `+4` mesh, `+8` dynamic-collision owner/object).
  `MSetPositionWIgnoreAttribute` skips entries whose flags share a bit with its mask; `TraceWorld` uses that to let bullets
  pass through non-solid collision.
- `ListGroundForCollision` does not search the whole stage. It picks from two lists that 0x43AEF0 builds around the
  player(s) each frame, *confirmed from disassembly*: landtable COLs (36-byte copies at 0x3B2E518, count int 0x3B36D3C, max 128,
  only COLs with a flag in 0x400003) and dynamic collision (12-byte entries at 0x3B32728, count int 0x3B36D38, max 128,
  only objects whose `twp->flag & 0x100` is set; registering dynamic collision sets that bit). Collision far from the player is
  therefore missing from traces.
- The camera's collision (around 0x435000) calls `MSetPositionWIgnoreAttribute` with mask 0x400002 (Water and an unnamed
  0x400000 bit), so 0x400000 is likely a "camera/things pass through" flag. Unrelated to the invisible-wall bug, which was CCL id 4 (above).

- There's no known general ray-cast function. `TraceWorld` (`world.cpp`) moves a small sphere along the segment with
  `MSetPosition` (0x43A030), after calling `ListGroundForCollision` around the segment so that collision far from
  the player is loaded too. The surface normal is estimated from the part of the movement that was clipped off.
  *Assumed; needs in-game validation.* Finding the game's real line-check routine would be a good improvement.

## Header fixes we carry

- `SADXFunctions.h`: `SetScreenTextureUVs(_DWORD)` has an unnamed parameter that the inline asm then uses;
  MSVC accepts this, clang doesn't. `tools/setup.sh` patches it to `(_DWORD a1)` / `mov eax, [a1]`.

## Open questions

- What each bit of `CCL_INFO::attr` means.
- Enemy health: SADX enemies die in one hit. Our per-enemy health exists only in the mod (`g_hp` in `world.cpp`).
- Bosses (E-101 Beta and others) use their own damage checks; only E-105 Zeta has been looked at (below).
