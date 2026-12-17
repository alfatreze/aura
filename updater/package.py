"""Build the DEV update envelope. The private key never goes into a build."""
from pathlib import Path
import argparse, hashlib, subprocess, struct, tempfile

pub = Path(__file__).with_name("dev-public.pem")
p = argparse.ArgumentParser()
p.add_argument("--key", type=Path)
p.add_argument("--verify", action="store_true")
p.add_argument("--header", type=Path)
p.add_argument("--version")
p.add_argument("--build", type=int)
p.add_argument("--notes", default="System & Diagnostics now shows your running Aura version. After restarting, look for 0.4.0-dev.3.")
a = p.parse_args()
if a.header:
    a.header.write_text('constexpr char devKey[] = R"PEM(' + pub.read_text() + ')PEM";\n')
    raise SystemExit
if a.verify:
    data=Path("Aura.aup").read_bytes()
    if data[:8]!=b"AURADEV1" or hashlib.sha256(data[512:]).digest()!=data[22:54]:
        p.error("invalid update")
    with tempfile.TemporaryDirectory() as d:
        sig=Path(d)/"sig"
        sig.write_bytes(data[256:512])
        subprocess.run(["openssl", "dgst", "-sha256", "-verify", pub, "-signature", sig], input=data[:256], check=True)
    raise SystemExit
if not a.key or not a.version or not a.build:
    p.error("signing requires --key, --version, --build")
if (a.key.stat().st_mode & 0o077):
    p.error("private key must be owner-only")
subprocess.run(["python3", "tests/check_title_build.py", "Aura.cia", str(a.build)], check=True)
cia = Path("Aura.cia").read_bytes()
if not 512 <= len(cia) <= 15*1024*1024:
    p.error("CIA size outside DEV envelope limits")
for s, limit in ((a.version, 31), (a.notes, 159)):
    if not s or len(s)>limit or not s.isascii() or not s.isprintable():
        p.error("invalid version or notes")
header = struct.pack("<8sQHI32s32s160s10x", b"AURADEV1", 0x000400000a0a0000,
                     a.build, len(cia), hashlib.sha256(cia).digest(), a.version.encode(), a.notes.encode())
with tempfile.TemporaryDirectory() as d:
    sig = Path(d)/"sig"
    subprocess.run(["openssl", "dgst", "-sha256", "-sign", a.key, "-out", sig], input=header, check=True)
    subprocess.run(["openssl", "dgst", "-sha256", "-verify", pub, "-signature", sig], input=header, check=True)
    if len(sig.read_bytes()) != 256:
        p.error("expected RSA-2048")
    Path("Aura.aup").write_bytes(header + sig.read_bytes() + cia)
