#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the staged ARM payloads inside the actual DSiWare output. No console I/O."""
import hashlib
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parent

def require(test, message):
    if not test:
        raise SystemExit(message)

def verify(bridge):
    data = bridge.read_bytes()
    require(len(data) >= 0x238 and data[12:16] == b"HAUL" and data[18] == 3 and
            struct.unpack_from("<Q", data, 0x230)[0] == 0x000300044841554C, "Wrong TWL title")
    start, _, load, size = struct.unpack_from("<IIII", data, 0x20)
    arm9 = data[start:start+size]
    require(start >= 0x200 and size == len(arm9), "Missing bridge ARM9")
    hashes = {path: h for h, path in (row.split() for row in (ROOT / 'SHA256SUMS').read_text().splitlines())}
    for cpu, max_bytes in [(7, 0x40000), (9, 0x20000)]:
        path = f'images/aura_sd{cpu}.bin'
        stage = (ROOT / path).read_bytes()
        require(hashlib.sha256(stage).hexdigest() == hashes[path], f"Unverified ARM{cpu} image")
        require(512 <= len(stage) <= max_bytes and len(stage) % 4 == 0, f"Bad ARM{cpu} length")
        require(arm9.count(stage) == 1 and (load + arm9.index(stage)) % 32 == 0, f"ARM{cpu} missing or misaligned")
        require(b'/_pico/' not in stage and b'picoLoader' not in stage, "Unexpected loader lookup")
        if cpu == 7:
            entry, = struct.unpack_from("<I", stage)
            require(entry == 0x06000414 and entry - 0x06000000 < len(stage), "Wrong ARM7 entry")
            require(stage.count(b'sd:/_nds/nds-bootstrap-release.nds\0') == 1, "Wrong bootstrap argv[0]")
        print(f"ARM{cpu} verified ({len(stage)} bytes)")
    print("Bridge SHA-256", hashlib.sha256(data).hexdigest())

if __name__ == "__main__":
    verify(Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT.parent / "AURA_TWL_BRIDGE.nds")
