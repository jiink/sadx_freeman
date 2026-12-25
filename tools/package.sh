#!/usr/bin/env bash
# Zips the built mod as build/HalfLifeGamma.zip. Usage: tools/package.sh [version] (default: the one in dist/mod.ini)
# config.ini is left out: 1-click installs overwrite every file in the zip, which would reset
# the player's settings. Without it the DLL and the mod manager use the same defaults.
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=build/package
rm -rf "$OUT" build/HalfLifeGamma.zip
mkdir -p "$OUT/HalfLifeGamma"
cp build/HalfLifeGamma.dll dist/mod.ini dist/configschema.xml "$OUT/HalfLifeGamma/"
if [ $# -gt 0 ]; then
  sed -i "s/^Version=.*/Version=$1/" "$OUT/HalfLifeGamma/mod.ini"
fi
(cd "$OUT" && python3 -m zipfile -c ../HalfLifeGamma.zip HalfLifeGamma)
echo "packaged build/HalfLifeGamma.zip"
