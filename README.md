# Freeman for SADX (personal mod)

First-person E-102 Gamma and Sonic with a Half-Life 1 style arsenal. Both keep Sonic Adventure's
own movement physics. Play as either in any of their stages. Settings live under "Configure Mod" in the
SA Mod Manager; for testing, Developer > "Boot straight into a stage" skips the menus and loads one directly.

Build from WSL: first `tools/setup.sh` (once), then `./install.sh`. Reverse-engineering notes: `docs/REVERSE_ENGINEERING.md`.
Sounds and first-person weapon models/animations are read at runtime from your own Half-Life install
(`valve/sound`, `valve/models/v_*.mdl`, plus `grenade.mdl` and `rpgrocket.mdl` for projectiles in flight); nothing is bundled. If a model is missing, a simple box stand-in is drawn.
The HUD is Half-Life's (sprites from `valve/sprites`): rings show as health, the stage clock sits in the suit slot (Gamma's time limit drains it).

## Controls
| Action | Mouse/keyboard | Controller |
|---|---|---|
| Look | mouse (raw input) | right stick |
| Fire / alt-fire | LMB / RMB | R / L |
| Reload | R | X |
| Weapon slots 1-5 (press again to cycle in slot) | 1-5 | |
| Next / prev weapon | wheel | Y / B (Gamma only) |
| Last weapon | Q | |
| Move / jump | WASD / Space (arrows still work) | left stick / A |
| Sonic's action (spin dash, light speed dash) | Ctrl | B |

As in Half-Life, the wheel and number keys highlight a weapon and fire takes it; turn on "Fast weapon switch" to switch at once.

Slots: 1 crowbar · 2 pistol, .357 · 3 MP5 (+M203), shotgun, crossbow (alt = zoom) ·
4 RPG (rockets follow the laser dot; hold alt and sweep over up to 8 enemies, release to fire a homing volley for one rocket), tau cannon (hold alt = charge), gluon gun ·
5 hand grenade (hold to cook). (The hivehand, satchel charges, laser tripmines and snarks are left out.)

Rings refill ammo for the weapon in your hands.
