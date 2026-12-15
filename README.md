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
- **Built-In Aura Installer (FBI Replacement)**:
  - **SD `.cia` Browser**: Icon-driven `Install` and `Install & Delete` with circular progress ring.
  - **Live Camera QR Scanner (`CAMU` + `quirc`)**: Scans `.cia` QR codes straight into `libcurl` + `mbedtls` downloads and installs.
  - **Wireless Mac Push (`port 5000`)**: Receives framed `AURA` v1 CRC-32 packets (`.cia`, `.nds`, `.json` themes, `.bmp` covers) straight from **[Aura Lens](../aura-lens/README.md)** (`aura-lens push <3ds-ip> <file>`).
- **Visual Library & Data Manager**: Manage installed Titles, clean orphaned Tickets, view Storage breakdown, back up Save metadata, and safely confirm two-tap Uninstalls with Title IDs cleanly tucked behind `(i)`.
- **Luma3DS Autoboot Ready (`Aura.cia`)**: Installs cleanly to the HOME Menu (`Title ID: 000400000A0A0000`, `UniqueId: 0xA0A00`) with full `AM`/`CAM`/`SOC`/`HTTP` service access.

---

## Building & Running

```bash
# Run native macOS C++20 controller, QR & Push Protocol tests (ASan + UBSan)
make -f Makefile.host test

# Build Aura.3dsx, Aura.smdh, and Aura.cia
make -j8 && make cia
```

### Installing & Testing
- **Azahar Emulator (macOS)**: Open [Azahar.app](file:///Users/abel.santos/Applications/Azahar.app) and load `Aura.3dsx` or install `Aura.cia` via File → Install CIA. When running inside an empty emulator NAND, Aura populates a 12-title showcase so you can preview CoverFlow, Glass Prism 3D parallax, Gift Unwrap, Display Studio, and Aura Installer immediately.
- **Real 3DS (Luma3DS)**: Install `Aura.cia` once with `FBI` or `Aura.3dsx`, or enable **Hbmenu / Luma3DS autoboot** pointing to Title ID `000400000A0A0000` (`Media Type: SD`).

Licensed under **Apache License, Version 2.0** — see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).
