#!/usr/bin/env python3
"""Hex-dump bytes at a virtual address in sonic.exe: readdata.py 0x91BA7C 48 [path/to/sonic.exe]"""
import sys
SECTIONS = [(0x7DB000, 0x3DB000, 0xB6B88), (0x892000, 0x492000, 0x3065000)]  # (va, file_off, size): .rdata, .data
va, n = int(sys.argv[1], 16), int(sys.argv[2])
exe = sys.argv[3] if len(sys.argv) > 3 else "/mnt/c/Program Files (x86)/Steam/steamapps/common/Sonic Adventure DX/sonic.exe"
for sva, off, size in SECTIONS:
    if sva <= va < sva + size:
        with open(exe, "rb") as f:
            f.seek(va - sva + off)
            data = f.read(n)
        for i in range(0, len(data), 16):
            print(f"{va + i:08x}: " + " ".join(f"{b:02x}" for b in data[i:i + 16]))
        break
else:
    sys.exit("address not in .rdata/.data")
