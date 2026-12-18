"""Build or verify the signed Aura DEV update without exporting the signing key."""
from pathlib import Path
import argparse
import hashlib
import struct
import subprocess
import sys
import tempfile

pub = Path(__file__).resolve().with_name("dev-public.pem")
title_check = pub.parent.parent / "tests" / "check_title_build.py"
title = 0x000400000A0A0000
header_format = struct.Struct("<8sQHI32s32s160s10x")
limit = 15 * 1024 * 1024

p = argparse.ArgumentParser()
p.add_argument("--key", type=Path)
p.add_argument("--verify", action="store_true")
p.add_argument("--header", type=Path)
p.add_argument("--version")
p.add_argument("--build", type=int)
p.add_argument("--notes")
a = p.parse_args()


def read_bounded(path, overhead=0):
    with path.open("rb") as f:
        data = f.read(limit + overhead + 1)
    if not 512 <= len(data) - overhead <= limit:
        p.error("CIA size outside DEV envelope limits")
    return data


def check_title(cia, build, directory):
    # Check exactly the bytes being signed or verified, even if a parallel
    # build replaces the original CIA while packaging is running.
    copy = directory / "check.cia"
    copy.write_bytes(cia)
    subprocess.run([sys.executable, title_check, copy, str(build)], check=True)


def check_signature(header, signature, directory):
    if len(signature) != 256:
        p.error("expected RSA-2048")
    sig = directory / "sig"
    sig.write_bytes(signature)
    subprocess.run(["openssl", "dgst", "-sha256", "-verify", pub, "-signature", sig],
                   input=header, check=True)


def field(data):
    value, end, padding = data.partition(b"\0")
    if not value or not end or any(padding) or any(c < 32 or c > 126 for c in value):
        p.error("invalid version or notes")
    return value.decode("ascii")


if a.header:
    a.header.write_text('constexpr char devKey[] = R"PEM(' + pub.read_text() + ')PEM";\n')
    raise SystemExit

package = Path("Aura.aup")
if a.verify:
    data = read_bounded(package, 512)
    header, signature, cia = data[:256], data[256:512], data[512:]
    magic, tid, build, size, digest, version, notes = header_format.unpack(header)
    if (magic != b"AURADEV1" or tid != title or not build or size != len(cia)
            or any(header[-10:]) or hashlib.sha256(cia).digest() != digest):
        p.error("invalid DEV package")
    version, notes = field(version), field(notes)
    if ((a.build is not None and build != a.build) or (a.version is not None and version != a.version)
            or (a.notes is not None and notes != a.notes)):
        p.error("package does not match the requested release")
    with tempfile.TemporaryDirectory() as d:
        check_signature(header, signature, Path(d))
        check_title(cia, build, Path(d))
    raise SystemExit

if not a.key or not a.key.is_file() or not a.version or not a.build or not 1 <= a.build <= 65535:
    p.error("signing requires --key, --version, --build (1..65535)")
if a.key.stat().st_mode & 0o077:
    p.error("private key must be owner-only")
if a.notes is None:
    a.notes = f"Aura {a.version} adds installation history and Air Sync delivery checks for Lens."
for s, length in ((a.version, 31), (a.notes, 159)):
    if not s or len(s) > length or not s.isascii() or not s.isprintable():
        p.error("invalid version or notes")
cia = read_bounded(Path("Aura.cia"))
header = header_format.pack(b"AURADEV1", title, a.build, len(cia), hashlib.sha256(cia).digest(),
                            a.version.encode(), a.notes.encode())
with tempfile.TemporaryDirectory(dir=".") as d:
    folder = Path(d)
    check_title(cia, a.build, folder)
    signature = subprocess.run(["openssl", "dgst", "-sha256", "-sign", a.key],
                               input=header, stdout=subprocess.PIPE, check=True).stdout
    check_signature(header, signature, folder)
    staged = folder / package
    staged.write_bytes(header + signature + cia)
    staged.replace(package)
