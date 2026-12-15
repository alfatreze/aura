# Aura Ecosystem — Licensing & Clean-Room Matrix

> **Purpose:** Preserve clean **Apache License 2.0** compliance across Aura, Aura Core, Aura Lite, Lumen, and Aura Lens while cleanly interoperating with external **GPL-3.0** Nintendo DS / 3DS community tools.

---

## 1. First-Party Repositories

| Repository | Role | License | Upstream Attribution / Notes |
| --- | --- | --- | --- |
| `aura-core` | Shared pure-C++20 theme tokens, kinetic physics, metadata, NDS banner decoder, i18n | **Apache-2.0** | Original work by Abel Santos |
| `aura` | Native Nintendo 3DS / 2DS launcher, hardened `.cia` / QR / Push v2 installer, Aura TWL Bridge | **Apache-2.0** | Original work by Abel Santos (links permissive homebrew SDK libs below) |
| `aura-lite` | DS / DSi flashcart launcher (Sakura UI + Pico-Loader / `nds-bootstrap` backends) | **Apache-2.0** / Upstream **Zlib / MIT** | Forked from `LNH-team/pico-launcher` (permissive Zlib/MIT compatible with Apache-2.0 distribution) |
| `lumen` | Minimal Slot-1 multi-shell bootloader switcher | **Apache-2.0** | Original work + permissive BlocksDS/libnds |
| `aura-lens` | macOS desktop & CLI companion (Rust + Tauri 2 + Svelte 5) | **Apache-2.0** | Original work (`#![forbid(unsafe_code)]`) |

---

## 2. Permissive Third-Party Libraries (Linked / Planned)

| Component | Usage | License | Policy |
| --- | --- | --- | --- |
| `libctru`, `citro2d`, `citro3d` | 3DS OS services, PICA200 2D/3D GPU rendering | **zlib** | Linked dynamically/statically at build time; attribution preserved in `NOTICE` |
| `BlocksDS` / `libnds` / `libfat` | Nintendo DS ARM7/ARM9 runtime for `aura-lite`, `lumen`, `twl-bridge` | **zlib / MIT** | Linked at build time; attribution preserved in `NOTICE` |
| `quirc` *(optional/planned)* | On-device QR frame decoding (`cam:u`) | **ISC** | Permissive; compatible with Apache-2.0 |
| `cacert.pem` (Mozilla / macOS trust store) | `romfs:/cacert.pem` TLS certificate validation for HTTPS QR `.cia` downloads | **MPL-2.0** (data bundle) | Bundled read-only inside `romfs`; no MPL source modifications needed |

---

## 3. GPL-3.0 / Copyleft External Ecosystem Boundary

**Hard Rule:** **Zero lines of GPL-3.0 source code may ever be copied into `aura`, `aura-core`, `aura-lite`, `lumen`, or `aura-lens`.**

Interoperability is strictly restricted to:
1. **External process/chainload invocation** (`APT_DoApplicationJump` / `hb:ldr` / `nds-bootstrap` `.ini` handoff), or
2. **Clean-room file-format / folder-layout compatibility** written from scratch using public platform specifications and `libctru` OS APIs.

| External Project | Upstream License | How Aura Interoperates | Clean-Room Boundary |
| --- | --- | --- | --- |
| `nds-bootstrap` | **GPL-3.0** | Aura stages `/_aura/nds-bootstrap.ini` (and Aura Lite backs up `/_nds/nds-bootstrap.ini`) and hands off via `AURA_TWL_BRIDGE.nds` / Aura Lite DS-mode chainload. | **Never** copy `nds-bootstrap` source or bundle GPL objects into `aura`; external `.nds` binary executed separately. |
| `TWiLight Menu++` | **GPL-3.0** | **Not used or fallen back to.** Aura uses its own Aura TWL Bridge + Aura Lite DS-mode backend. | Removed hard-coded TWiLight chainload in v0.1. |
| `Checkpoint` | **GPL-3.0** | v0.3 Save + ExtData backups target the interoperable `sdmc:/3ds/Checkpoint/saves/<TID> <Title>/` folder convention so users can switch tools safely. | Written 100% clean-room in Aura using `libctru` `FSUSER_OpenArchive` (`ARCHIVE_USER_SAVEDATA` / `ARCHIVE_EXTDATA`); zero Checkpoint code copied. |
| `Luma3DS` | **GPL-3.0** | Required runtime CFW providing `hb:ldr` IPC for `.3dsx` launching, exception handlers, and Rosalina/layeredFS features. | Never bundled in Aura binaries and never auto-modifies `/luma/config.ini`. |
| `GodMode9` / `boot9strap` | **GPL-3.0** / **MIT** | Downloaded on demand by the user through Aura Lens CFW Wizard with SHA-256 verification. | If any future release archive of Aura Lens bundles a GPL binary offline, the distribution **must** ship the matching GPL-3.0 `COPYING` text and complete corresponding source code or written source offer. |

---

## 4. Non-Redistributable External Assets

| Asset Source | Rule |
| --- | --- |
| **GameTDB Cover Artwork** | Fetched strictly per-user at runtime/sync time inside Aura Lens (`v0.3`). **Never** check GameTDB artwork into git repositories or redistribute cover packs in releases. |
| **Game ROMs / CIAs / Firmware Keys** | Never bundled, indexed from external stores, or fetched from unpinned URLs. Only user-owned local SD files, authenticated Push v2 transfers, and HTTPS+SHA-256 hash-pinned QR payloads are supported. |
