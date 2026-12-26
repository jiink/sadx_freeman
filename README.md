# Freeman for SADX

YouTube video showing all Gamma levels:

[![showcase video](https://img.youtube.com/vi/HDLhUDGTPCA/0.jpg)](https://www.youtube.com/watch?v=HDLhUDGTPCA)

Play as Gordon Freeman from Half-Life 1 in Sonic Adventure DX.

You'll need your own copy of Half-Life 1 on your computer.

This is intended to be played as **E-102 Gamma in Trial mode**. I recommend against playing it in Adventure mode.

It keeps the original game's movement physics so you can complete all the levels without trouble.

You can also play as Sonic if you enable the mod setting for it if you're curious, but I don't recommend it.

## Installation (Windows)
This installs like any other SA Mod Manager mod. You need:
- Sonic Adventure DX, already set up with the [SA Mod Manager](https://github.com/X-Hax/SA-Mod-Manager)
- A Half-Life installation, for the sounds, models, and HUD

### 1-click install
**[Install with SA Mod Manager](https://jiink.github.io/sadx_freeman/install.html)** opens a page with the install button. Or copy this link into an address bar:

```
sadxmm:https://github.com/jiink/sadx_freeman/releases/latest/download/FreemanSADX.zip,name:Freeman%20for%20SADX,author:jiink,folder:FreemanSADX
```

In SA Mod Manager, go to "Game Config > Graphics > Other Graphics Options > Enhancements" and set Renderer Backend to **Direct3D 9** or else particle effects from weapons won't work.

![alt text](samodmand3d9.png)

If Half-Life isn't in C:\Program Files (x86)\Steam\steamapps\common\Half-Life, select the mod, open "Configure Mod" and set Half-Life folder to the folder that contains valve.

Save and start the game from the mod manager.

### Manual install
1. Download [`FreemanSADX.zip`](https://github.com/jiink/sadx_freeman/releases/latest/download/FreemanSADX.zip) from the latest
   [release](https://github.com/jiink/sadx_freeman/releases).
2. Extract the `FreemanSADX` folder into the `mods` folder inside your SADX folder.
3. Open the SA Mod Manager (or refresh its mod list) and tick **Freeman for SADX**.
4. If your Half-Life installation isn't in `C:\Program Files (x86)\Steam\steamapps\common\Half-Life`, select the mod, open "Configure Mod" and set
   **Half-Life folder** to the folder that contains `valve`.
5. Save and start the game from the mod manager.

## Building from source (WSL)

Refer to [AI-GEN-README.md](/AI-GEN-README.md)

## Controls
| Action | Mouse/keyboard | Controller |
|---|---|---|
| Look | mouse | right stick |
| Fire / alt-fire | LMB / RMB | R / L |
| Reload | R | X |
| Weapon slots 1-5 (press again to cycle in slot) | 1-5 | |
| Next / prev weapon | wheel | Y / B |
| Last weapon | Q | |
| Move / jump | WASD (or arrows) / Space | left stick / A |

Some weapons are excluded from this mod.

Rings refill ammo for the weapon in your hands.

## Mod compatibility

This works fine with:
- Dreamcast Characters Pack by ItsEasyActually
- Dreamcast Conversion by PkR
- Lantern Engine by x-hax.

Anything else: no clue.

## AI disclosure

AI wrote everything except this readme. I do not understand how any of this mod works.
