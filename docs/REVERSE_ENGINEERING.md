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
- Calling convention: almost everything is `__cdecl`, with arguments pushed right to left. So in
  `push A; push B; push C; push D; call f` the last value pushed (D) is the **first** argument.

## Collision (CCL) and damage

- **`colliwk::id` is the collision list id**, the 4th argument of `CCL_Init(tp, info, nbInfo, id)`
  (0x41CAF0). *Confirmed:* `CCL_Init` stores `(Uint8)arg4` into `cwp->id`, and ids 2, 3 and 7 also
  get flag `0x40`.
  - `0` = player (`CCL_IsHitPlayerEx` 0x41C6E0 checks `hit_twp->cwp->id == 0`). *Confirmed.*
  - `1` = bullet / projectile that hurts enemies (`CCL_IsHitBulletEx` 0x41C750 checks `id == 1`). *Confirmed.*
  - `4` = the most common id in code near `EnemyCheckDamage` callers, so it is assumed to be "enemy".
    `2` and `3` also show up there. *Assumed.*
- **`EnemyCheckDamage(twp, ewp)`** (0x4CE030), *confirmed from disassembly*:
  - If `twp->flag & 4` (the collision system has registered a hit) **and**
    (`CCL_IsHitPlayer(twp)` or `CCL_IsHitBullet(twp)`), the enemy is damaged.
  - Otherwise it returns `CheckItemExplosion(&twp->pos)` (0x4C0550), i.e. the enemy is inside an item-box bomb.
  - So spawning a short-lived task with an id-1 collision sphere that overlaps an enemy kills it through
    the game's own death path (explosion, score, Gamma time bonus). `world.cpp` `SpawnKillSphere` does exactly this.
- **Gamma's bullet CCL_INFO** at `0x91BA7C` (used by `CCL_Init(..., 1, 1)` at 0x47170B), *confirmed bytes*:
  `kind 0, form 0 (sphere), push 0xF0, damage 0x4E, attr 0x400, center (2,-1,0), radius 5`.
  We copy it as our bullet template. Other id-1 infos with different damage bytes:
  `0x927D18` (0x4D), `0x98201C` (0xCF), `0x9BF260` (0x42). What each bit of `damage` means is still unknown.
- To list possible hit targets, walk `ObjectListThing[0..7]` (0x3ABDBC4, the task list heads),
  following `next` and `ctp` (children). Keep tasks that have `twp->cwp` with an id other than 0 or 1.
  *Assumed:* this works, but the in-game hit rate hasn't been checked.

## Camera

- **Angle convention** (from `CamcontSetCameraLOOKAT` 0x435C70), *confirmed from disassembly*:
  - `ang.y = atan2(cam.x - tgt.x, cam.z - tgt.z)` measures the *back* vector, so
    forward = `(-sin y·cos x, sin x, -cos y·cos x)`.
  - `ang.x = atan2(tgt.y - cam.y, horizontal_dist)`, so **positive pitch looks up**.
  - Angles are BAMS: `0x10000` = 360°.
- `CameraDisplay` (0x4370F0) is just a 5-byte `jmp 0x436CD0`. `Camera` exec (0x438090) also calls 0x436CD0.
  We hook both and overwrite `camera_twp->pos/ang` after the stock camera has run, so its internal
  state, events and act changes keep working. *Assumed:* the view is built from `camera_twp`
  at display time.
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

- `perG[0]` (`PDS_PERIPHERAL`, 0x3B0E7F0) is the controller state that game logic reads. Clearing bits in
  `on/press/release/old` inside `OnInput` hides them from the game. That is how Gamma's own attack (B/X) and
  the camera triggers are turned off.
- `WindowHandle` (0x3D0FD30) is the render window. We subclass it to receive `WM_INPUT` (raw mouse).

## Geometry traces

- There's no known general ray-cast function. `TraceWorld` (`world.cpp`) moves a small sphere along the segment with
  `MSetPosition` (0x43A030), after calling `ListGroundForCollision` around the segment so that collision far from
  the player is loaded too. The surface normal is estimated from the part of the movement that was clipped off.
  *Assumed; needs in-game validation.* Finding the game's real line-check routine would be a good improvement.

## Header fixes we carry

- `SADXFunctions.h`: `SetScreenTextureUVs(_DWORD)` has an unnamed parameter that the inline asm then uses;
  MSVC accepts this, clang doesn't. `tools/setup.sh` patches it to `(_DWORD a1)` / `mov eax, [a1]`.

## Open questions

- What each bit of `CCL_INFO::damage` and `attr` means.
- Whether ids 2 and 3 are breakable objects or something else (it decides what bullets should be able to hit).
- Enemy health: SADX enemies die in one hit. Our per-enemy health exists only in the mod (`g_hp` in `world.cpp`).
- Bosses (E-101 Beta and others) use their own damage checks and haven't been looked at.
