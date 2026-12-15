<div align="center">

# Aura

**Native Nintendo 3DS launcher & built-in `.cia` / QR / wireless installer powered by `citro2d`, stereoscopic 3D depth, and [`aura-core`](../aura-core/README.md).**

[![License: Apache 2.0](https://img.shields.io/badge/License-Apache_2.0-ff8db8.svg)](LICENSE)
[![Platform: Nintendo 3DS / 2DS (Luma3DS)](https://img.shields.io/badge/Platform-3DS%20%2F%202DS%20(Luma3DS)-ff6fa8.svg)](#building--running)

</div>

---

## Highlights

- **Unified 3DS + DS + Cart Library (>300 Titles)**: Scans installed SD 3DS titles, Virtual Console / DSiWare (`AM`), SD `.nds` ROMs (via `nds-bootstrap`), and Slot-1 cartridges (`Lumen`) — bypassing the stock HOME Menu 300-title limit.
- **Cover-Tinted Glass Prism & Stereoscopic 3D**: Top screen renders `400×240` per eye with Z-plane parallax, drifting sakura petals, and a beveled acrylic glass prism around each floating game case that adopts the cover's accent and sweeps specular highlights as you move.
- **Built-In Aura Installer (FBI Replacement)**: Icon-driven `.cia` `Install` / `Install & Delete` from `sdmc:/cias/`, camera QR/URL installation hooks, and wireless push reception from **[Aura Lens](../aura-lens/README.md)** on Mac (`port 5000`).
- **Visual Library & Data Manager**: Manage installed Titles, Tickets, Storage breakdown, and metadata save backups with Title IDs cleanly tucked behind `(i)`.
- **Shared Aura 2.0 Ecosystem**: Shares contrast math, all 10 curated Light & Dark themes, 4-beat Gift Unwrap, and `/_aura/` schemas with **[Aura Lite](../aura-lite/README.md)** and **[Lumen](../lumen/README.md)**.

---

## Building & Running

```bash
# Run native macOS C++20 controller & schema tests (ASan + UBSan)
make -f Makefile.host test

# Build Aura.3dsx and Aura.smdh using devkitPro (3ds-dev + libctru + citro2d)
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
export PATH=$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH
make -j8
```

### Quick Test in Azahar (macOS)
Open [Azahar.app](file:///Users/abel.santos/Applications/Azahar.app) and load `Aura.3dsx`. When running inside an empty emulator NAND, Aura automatically populates a full 12-title showcase so you can preview CoverFlow, Glass Prism 3D parallax, Gift Unwrap, Utilities Hub, Display Studio, and Aura Installer immediately.

Licensed under **Apache License, Version 2.0** — see [`LICENSE`](LICENSE).
