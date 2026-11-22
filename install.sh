#!/usr/bin/env bash
# Build and copy the DLL into the SADX mods folder (config.ini there is left alone).
set -euo pipefail
cd "$(dirname "$0")"
./build.sh
M="/mnt/c/Program Files (x86)/Steam/steamapps/common/Sonic Adventure DX/mods/HalfLifeGamma"
mkdir -p "$M"
cp build/HalfLifeGamma.dll dist/configschema.xml "$M/"
[ -f "$M/mod.ini" ] || cp dist/mod.ini "$M/"
[ -f "$M/config.ini" ] || cp dist/config.ini "$M/"
echo "installed to $M"
