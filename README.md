<div align="center">

# Aura (Calm & Safe · Multi-Profile & Save Engine)

**Native Nintendo 3DS launcher & hardened `.cia` / QR / Push v2 installer powered by `citro2d`, stereoscopic 3D depth, and [`aura-core`](https://github.com/alfatreze/aura-core).**

[![License: Apache 2.0](https://img.shields.io/badge/License-Apache_2.0-ff8db8.svg)](LICENSE)
[![Platform: Nintendo 3DS / 2DS (Luma3DS)](https://img.shields.io/badge/Platform-3DS%20%2F%202DS%20(Luma3DS)-ff6fa8.svg)](#building--running)

</div>

---

## Highlights (Shipped in v0.1–v0.3)

- **Unified 3DS + Homebrew + DS + Cart Library (>300 Titles)**: Scans installed SD 3DS titles, Virtual Console / DSiWare (`AM`), `.3dsx` homebrew (`sdmc:/3ds` via Luma `hb:ldr` IPC), SD `.nds` ROMs with static & animated v0x0103 `32×32` DSi banner icons, and Slot-1 cartridges (`MEDIATYPE_GAME_CARD` / `Lumen`), backed by a warm-boot binary cache (`sdmc:/_aura/library_index.bin`) bypassing the 300-title HOME limit.
- **Dynamic Old 3DS ↔ New 3DS Scaling (`APT_CheckNew3DS`)**:
  - **Old 3DS / 2DS**: Bounded 40-icon PICA200 LRU cache, lighter effect rings, 128 KiB SOC buffer, and `APT_SetAppCpuTimeLimit(30)` for non-blocking background CIA installs.
  - **New 3DS / 2DS XL**: `804 MHz` L2 speedup (`osSetSpeedupEnable`), 128-icon LRU cache, C-Stick glass reflection inspection (`ir:rst`), `ZL`/`ZR` shortcuts, and Core 2 background CIA installs.
- **System Sheet, Rotating Logs, i18n & Accessibility**: Live hardware/battery/Wi-Fi/SD/Luma diagnostics sheet, rotating 64 KB SD logs (`/_aura/logs/aura.log`), 5-language UI (`En`, `Es`, `Ja`, `Fr`, `De`), and **High Contrast** / **Reduced Motion** toggles in Display Studio.
- **Cover-Tinted Glass Prism & Stereoscopic 3D**: Fixed `400×240` per-eye stereo pipeline with dominant icon accent extraction, Z-plane parallax, and drifting sakura petals.
- **Hardened Aura Installer (Calm & Safe)**:
  - **Worker-Thread CIA Installer**: Runs off the main UI loop with RAII sleep lock (`aptSetSleepAllowed(false)`), low-battery/charger preflight gate (`ptm:u`), SD free-space check (`FSUSER_GetArchiveResource`), single end-of-install `FSFILE_Flush`, and boot-time interrupted import recovery (`AM_GetPendingTitleList`).
  - **Push Protocol v2 (`port 5000` + UDP `5001`)**: Listener is **off by default** and binds only while the Receive sheet is open; requires `sslc` hardware CSPRNG for the 6-digit pairing code (fails closed if unavailable); uses `HMAC-SHA256` authentication over all 6 supported payload kinds (`.cia`, `.nds`, theme `.json`, cover `.bmp`, effect `.json`, effect sprite `.png`/`.bmp`), LAN UDP discovery, Tap-to-Accept sheet (`ACCEPT:<hmac>`), exclusive `.part` staging, `VERIFYING` heartbeat during closed-file `SHA-256` rehash, authenticated `OK:<hmac>` ACK, per-generation staged Backdrop FX commits, and a separate explicit **Confirm CIA Install** modal before AM installation ([Wire Spec & Threat Model](docs/PUSH_V2_SPEC_AND_THREAT_MODEL.md)).
  - **HTTPS + SHA-256 Pinned QR Downloads**: Validates TLS certificates against bundled `romfs:/cacert.pem`, blocks insecure HTTP / unpinned URLs, displays effective origin + TMD Title ID in a separate **Confirm CIA Install** modal with a keep/delete toggle, and supports `B` cancellation.
  - **Read-Only Orphan Ticket Audit**: Inspects orphaned user application tickets cleanly without deleting tickets.
- **Built-In Activity Log, 8-Page Game Notes & 10-Theme Studio**: Interactive dot-grid stylus notes (`/_aura/notes/notes.txt`), 14-day Activity Log, and 10 Aura 2.0 themes.
- **Least-Privilege `aura.rsf` & Clean-Room Licensing**: Drops raw NAND/TWLN/WNAND mounts, `CategorySystemApplication`, `CreateSeed`, `Debug`, and kernel backdoor SVCs; fixes `ProcessDataCache` SVC IDs (`0x52`–`0x54`). See [GPL / Apache-2.0 Licensing Matrix](docs/LICENSING_MATRIX.md).
- **Clean-Room User Save Engine & Multi-Profile Isolation**: In-drawer **Save Backup / Restore** supports 3DS User SaveData (`ARCHIVE_USER_SAVEDATA` -> Checkpoint-compatible `sdmc:/3ds/Checkpoint/saves/<TID> <Title>/`) and partitioned DS `.sav` backups (`/_aura/saves/<uid8>/<CODE4>_<fnv32>/slot<N>/`); **ExtData (`ARCHIVE_EXTDATA`) is explicitly excluded**. Restores verify `.meta.json` manifests (with explicit opt-in required for unverified external imports), create pre-restore safety backups, and display source profile, ROM, and slot metadata before writing. Multi-user profiles isolate favorites, playtime, DS `.sav` files (`.sav` / `.sav1`–`.sav3`), and 3DS User SaveData via a crash-safe save swap, launch-drift quarantine recovery (`QuarantinePicker`), and fresh-save confirmation.
- **Aura-Native DS & Local Convenience Controls**: SD `.nds` launches stage Aura's isolated `/_aura/nds-bootstrap.ini` without touching `/_nds/nds-bootstrap.ini` and hand off via `twl-bridge/AURA_TWL_BRIDGE.nds` ([Aura TWL Bridge Spike](docs/AURA_TWL_BRIDGE_SPIKE.md); requires external `nds-bootstrap` binary on SD). Includes Guest Lock and Kid-Lock PIN as local convenience controls (not strong security; both are toggleable/clearable locally).

---

## Capability & Verification Status Matrix

| Status | Capabilities | Notes / Verification Basis |
| --- | --- | --- |
| **Integrated & Host-Verified (Hardware Pending)** | Clean-room User SaveData (`ARCHIVE_USER_SAVEDATA`) + partitioned DS `.sav` backup/restore (ExtData excluded); 6-step crash-safe 3DS save swap + fresh-save consent + quarantine recovery; Push v2 (OS `sslc` CSPRNG pairing, `HMAC-SHA256` header, authenticated `ACCEPT:` & `OK:` HMAC, `VERIFYING` heartbeat, 6 payload kinds, separate CIA confirm); HTTPS-only SHA-256 pinned QR downloads (`romfs:/cacert.pem` + `quirc`); fail-closed CIA worker (streamed install SHA-256) + Aura-owned pending import recovery; O3DS/N3DS memory/LRU budgets; `AIDX` v3 binary cache; Backdrop FX per-generation loader & runtime; Guest Lock & Kid-Lock PIN convenience controls | Verified on macOS host with `make -f Makefile.host test` (ASan + UBSan) and compiled for 3DS with `make all-packages -j8`; real-hardware behavior remains subject to the hardware gates below |
| **Staged / External Handoff** | SD `.nds` launch stages `/_aura/nds-bootstrap.ini` + `AURA_TWL_BRIDGE.nds`; `.3dsx` launch via Luma3DS `hb:ldr` IPC; Rosalina `Memories` screenshot viewer (`/luma/screenshots`) | Requires user-supplied external `nds-bootstrap` binary on SD for DS ROMs and Luma3DS `hb:ldr` at runtime for `.3dsx` titles |
| **Pending Real-Hardware Gates** | Old 3DS `< 40 MB` peak heap verification; `.3dsx` vs `.cia` OS service permissions (`am:net`, `ptm:u`, `cam:u`, `ir:rst`, `fs:USER`); physical power-cut recovery during 6-step save swaps & CIA staging; 100-cycle `cam:u` QR camera + Push v2 receiver endurance | Not yet signed off on physical Old 3DS / New 3DS hardware |

---

## Building & Running

```bash
# Run native macOS C++20 host tests (ASan + UBSan: Push v2 fuzzing, QR pinning, AM error paths, binary index)
make -f Makefile.host test

# Build Aura.3dsx, Aura.smdh, RomFS CA bundle, and Aura.cia
make all-packages -j8
```

### Installing & Testing
- **Aura Lens Desktop**: Click **Install Aura on 3DS SD** in [Aura Lens](https://github.com/alfatreze/aura-lens) to atomically stage `/3ds/Aura/Aura.3dsx`, `/cias/Aura.cia`, and `/_aura/AURA_TWL_BRIDGE.nds` with SHA-256 verification.
- **Azahar Emulator / Real 3DS (Luma3DS)**: Load `Aura.3dsx` via Homebrew Launcher or install `Aura.cia` (`Title ID: 000400000A0A0000`).

Licensed under **Apache License, Version 2.0** — see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).
