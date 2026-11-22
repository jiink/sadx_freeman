#!/usr/bin/env bash
# Cross-compiles the SADX mod DLL (32-bit MSVC ABI) from Linux/WSL using clang-cl + lld-link + xwin.
set -euo pipefail
cd "$(dirname "$0")"
X=${XWIN:-$HOME/xwin}
ML=third_party/sadx-mod-loader/SADXModLoader/include
OUT=build; mkdir -p $OUT
CFLAGS=(--target=i686-pc-windows-msvc /std:c++17 /O2 /EHsc /MT /Zi -fms-compatibility -fms-extensions
  -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS
  /imsvc $X/crt/include /imsvc $X/sdk/include/ucrt /imsvc $X/sdk/include/um /imsvc $X/sdk/include/shared
  -I$ML -Isrc -Wno-microsoft -Wno-unused-value -Wno-ignored-attributes -Wno-invalid-offsetof -Wno-writable-strings
  -Wno-unknown-pragmas -Wno-pragma-pack -Wno-language-extension-token -Wno-unused-function -Wno-c++11-narrowing)
OBJS=()
for f in src/*.cpp; do
  o=$OUT/$(basename "${f%.cpp}").obj
  bin/clang-cl "${CFLAGS[@]}" /c "$f" /Fo"$o"
  OBJS+=("$o")
done
bin/lld-link /dll /debug /ignore:4099 /machine:x86 /libpath:$X/crt/lib/x86 /libpath:$X/sdk/lib/um/x86 /libpath:$X/sdk/lib/ucrt/x86 \
  /map:$OUT/HalfLifeGamma.map /out:$OUT/HalfLifeGamma.dll "${OBJS[@]}" user32.lib kernel32.lib winmm.lib ole32.lib xaudio2.lib
echo "built $OUT/HalfLifeGamma.dll"
