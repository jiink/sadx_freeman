# This reamde is AI generated

## Building from source (WSL)
You need git, clang and a stable Rust toolchain from rustup. Run `tools/setup.sh` once to fetch the mod loader headers and the Windows SDK,
then run `./install.sh` whenever you want to build and install.

`install.sh` is a developer shortcut for the manual steps above. It:
1. Runs `build.sh`, which compiles `src/` into `build/HalfLifeGamma.dll`.
2. Creates `mods/HalfLifeGamma` in the default Steam SADX folder if it doesn't exist. If your game is elsewhere, edit the `M=` line in the script.
3. Copies in `HalfLifeGamma.dll` and `configschema.xml`, overwriting the old ones.
4. Copies in `mod.ini` and `config.ini` from `dist/` only if they aren't there yet, so your settings are kept.

It doesn't enable the mod; tick it in the SA Mod Manager the first time.

### Releasing
Push a tag starting with `v`, and GitHub Actions (`.github/workflows/release.yml`) builds the mod and attaches `HalfLifeGamma.zip` to that tag's release:
```bash
git tag v0.2.0 && git push origin v0.2.0
```
The tag sets the version shown in the mod manager. To make the same zip locally, run `./build.sh`, then `tools/package.sh`.

Reverse-engineering notes: `docs/REVERSE_ENGINEERING.md`.
