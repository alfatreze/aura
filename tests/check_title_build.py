"""Check the title ID and title version written by makerom before bundling."""
from pathlib import Path
import struct
import sys

data = Path(sys.argv[1]).read_bytes()
tmd = sum((n + 63) & ~63 for n in struct.unpack_from('<I4xII', data))
if data[tmd:tmd+4] != bytes.fromhex('00010004'):
    raise SystemExit('Unexpected TMD signature format')
body = tmd + 0x140
title = data[body+0x4c:body+0x54].hex()
version, = struct.unpack_from('>H', data, body+0x9c)
if title != '000400000a0a0000' or version != int(sys.argv[2]) or version == 0:
    raise SystemExit(f'Unexpected Aura title {title} or version {version}')
print(f'Aura CIA title {title}, build {version}')
