<div align="center">

# Aura (v0.1 + v0.2 — Calm & Safe · Safe Install)

**Native Nintendo 3DS launcher & hardened `.cia` / QR / Push v2 installer powered by `citro2d`, stereoscopic 3D depth, and [`aura-core`](../aura-core/README.md).**

[![License: Apache 2.0](https://img.shields.io/badge/License-Apache_2.0-ff8db8.svg)](LICENSE)
[![Platform: Nintendo 3DS / 2DS (Luma3DS)](https://img.shields.io/badge/Platform-3DS%20%2F%202DS%20(Luma3DS)-ff6fa8.svg)](#building--running)

</div>

---

## Highlights (Shipped in v0.1 + v0.2)

- **Unified 3DS + Homebrew + DS + Cart Library (>300 Titles)**: Scans installed SD 3DS titles, Virtual Console / DSiWare (`AM`), `.3dsx` homebrew (`sdmc:/3ds` via Luma `hb:ldr` IPC), SD `.nds` ROMs with static & animated v0x0103 `32×32` DSi banner icons, and Slot-1 cartridges (`MEDIATYPE_GAME_CARD` / `Lumen`), backed by a warm-boot binary cache (`sdmc:/_aura/library_index.bin`) bypassing the 300-title HOME limit.
- **Dynamic Old 3DS ↔ New 3DS Scaling (`APT_CheckNew3DS`)**:
  - **Old 3DS / 2DS**: Bounded 40-icon PICA200 LRU cache, lighter effect rings, 128 KiB SOC buffer, and `APT_SetAppCpuTimeLimit(30)` for non-blocking background CIA installs.
  - **New 3DS / 2DS XL**: `804 MHz` L2 speedup (`osSetSpeedupEnable`), 128-icon LRU cache, C-Stick glass reflection inspection (`ir:rst`), `ZL`/`ZR` shortcuts, and Core 2 background CIA installs.
- **System Sheet, Rotating Logs, i18n & Accessibility**: Live hardware/battery/Wi-Fi/SD/Luma diagnostics sheet, rotating 64 KB SD logs (`/_aura/logs/aura.log`), 5-language UI (`En`, `Es`, `Ja`, `Fr`, `De`), and **High Contrast** / **Reduced Motion** toggles in Display Studio.
- **Cover-Tinted Glass Prism & Stereoscopic 3D**: Fixed `400×240` per-eye stereo pipeline with dominant icon accent extraction, Z-plane parallax, and drifting sakura petals.
- **Hardened Aura Installer (Calm & Safe)**:
  - **Worker-Thread CIA Installer**: Runs off the main UI loop with RAII sleep lock (`aptSetSleepAllowed(false)`), low-battery/charger preflight gate (`ptm:u`), SD free-space check (`FSUSER_GetArchiveResource`), single end-of-install `FSFILE_Flush`, and boot-time interrupted import recovery (`AM_GetPendingTitleList`).
  - **Push Protocol v2 (`port 5000` + UDP `5001`)**: Listener is **off by default** and binds only while the Receive sheet is open; uses a fresh 6-digit pairing code, `HMAC-SHA256` authentication over header & filename, LAN UDP discovery, Tap-to-Accept sheet (Title, TID, size), receiver-owned post-install `.cia` delete toggle, `.part` atomic non-overwrite commit, and FAT32 `4 GiB − 1` cap ([Wire Spec & Threat Model](docs/PUSH_V2_SPEC_AND_THREAT_MODEL.md)).
  - **HTTPS + SHA-256 Pinned QR Downloads**: Validates TLS certificates against bundled `romfs:/cacert.pem`, blocks insecure HTTP / unpinned URLs, and requires confirmation before downloading.
  - **Read-Only Orphan Ticket Audit**: Inspects orphaned user application tickets cleanly without deleting tickets.
- **Built-In Activity Log, 8-Page Game Notes & 10-Theme Studio**: Interactive dot-grid stylus notes (`/_aura/notes/notes.txt`), 14-day Activity Log, and 10 Aura 2.0 themes.
- **Least-Privilege `aura.rsf` & Clean-Room Licensing**: Drops raw NAND/TWLN/WNAND mounts, `CategorySystemApplication`, `CreateSeed`, `Debug`, and kernel backdoor SVCs; fixes `ProcessDataCache` SVC IDs (`0x52`–`0x54`). See [GPL / Apache-2.0 Licensing Matrix](docs/LICENSING_MATRIX.md).
- **Save Note & Aura-Native DS Roadmap**: In-drawer **Save Note (v0.3)** writes lightweight `.note.txt` metadata today (Checkpoint-compatible Save + ExtData backups ship in v0.3). SD `.nds` launches stage Aura's isolated `/_aura/nds-bootstrap.ini` without touching `/_nds/nds-bootstrap.ini`; includes the [Aura TWL Bridge Starter](docs/AURA_TWL_BRIDGE_SPIKE.md) (`twl-bridge/AURA_TWL_BRIDGE.nds`).

---

## Building & Running

```bash
# Run native macOS C++20 host tests (ASan + UBSan: Push v2 fuzzing, QR pinning, AM error paths, binary index)
make -f Makefile.host test

# Build Aura.3dsx, Aura.smdh, RomFS CA bundle, and Aura.cia
make -j8 && make cia
```

### Installing & Testing
- **Aura Lens Desktop**: Click **Install Aura on 3DS SD** in [Aura Lens](../aura-lens/README.md) to atomically stage `/3ds/Aura/Aura.3dsx` and `/cias/Aura.cia` with SHA-256 verification.
- **Azahar Emulator / Real 3DS (Luma3DS)**: Load `Aura.3dsx` via Homebrew Launcher or install `Aura.cia` (`Title ID: 000400000A0A0000`).

Licensed under **Apache License, Version 2.0** — see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).
