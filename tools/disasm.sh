#!/usr/bin/env bash
# Disassemble sonic.exe's .text into build/sonic.asm (Intel syntax) for grep/awk.
set -euo pipefail
cd "$(dirname "$0")/.."
EXE=${1:-"/mnt/c/Program Files (x86)/Steam/steamapps/common/Sonic Adventure DX/sonic.exe"}
mkdir -p build
i686-w64-mingw32-objdump -d -M intel --start-address=0x401000 --stop-address=0x7DB000 "$EXE" > build/sonic.asm
echo "wrote build/sonic.asm"
