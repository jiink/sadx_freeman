#!/usr/bin/env bash
# One-time setup on WSL/Linux: mod loader headers (+ our patch), MSVC SDK via xwin, tool symlinks.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p third_party bin
if [ ! -d third_party/sadx-mod-loader ]; then
  git clone --depth 1 https://github.com/X-Hax/sadx-mod-loader.git third_party/sadx-mod-loader
fi
H=third_party/sadx-mod-loader/SADXModLoader/include/SADXFunctions.h
sed -i 's/static inline int SetScreenTextureUVs(_DWORD)/static inline int SetScreenTextureUVs(_DWORD a1)/; s/mov eax, \[_DWORD\]/mov eax, [a1]/' "$H"
command -v xwin >/dev/null || cargo install xwin
[ -d "$HOME/xwin/crt" ] || xwin --accept-license --arch x86 splat --output "$HOME/xwin"
LLD=$(find "$HOME/.rustup/toolchains" -path '*stable*' -name rust-lld | head -1)
ln -sf "$LLD" bin/lld-link
ln -sf "$(command -v clang-18 || command -v clang)" bin/clang-cl
echo "setup done; run ./install.sh"
