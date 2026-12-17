# Aura Ecosystem — Licensing & Clean-Room Matrix

> **Purpose:** Preserve clean **Apache License 2.0** compliance across Aura, Aura Core, Aura Lite, Lumen, and Aura Lens while cleanly interoperating with external **GPL-3.0** Nintendo DS / 3DS community tools.

---

## 1. First-Party Repositories

| Repository | Role | License | Upstream Attribution / Notes |
| --- | --- | --- | --- |
| `aura-core` | Shared pure-C++20 theme tokens, kinetic physics, metadata, NDS banner decoder, i18n | **Apache-2.0** | Original work by Abel Santos |
| `aura` | Native Nintendo 3DS / 2DS launcher, hardened `.cia` / QR / Air Sync installer, Aura TWL Bridge | **Apache-2.0** | Original work by Abel Santos (links permissive homebrew SDK libs below) |
| `aura-lite` | DS / DSi flashcart launcher (Sakura UI + Pico-Loader / `nds-bootstrap` backends) | **Apache-2.0** / Upstream **Zlib / MIT** | Forked from `LNH-team/pico-launcher` (permissive Zlib/MIT compatible with Apache-2.0 distribution) |
| `lumen` | Minimal Slot-1 multi-shell bootloader switcher | **Apache-2.0** | Original work + permissive BlocksDS/libnds |
| `aura-lens` | macOS desktop & CLI companion (Rust + Tauri 2 + Svelte 5) | **Apache-2.0** | Original work (`#![forbid(unsafe_code)]`) |

---

## 2. Permissive Third-Party Libraries (Linked / Bundled)

| Component | Usage | License | Policy |
| --- | --- | --- | --- |
| `libctru`, `citro2d`, `citro3d` | 3DS OS services, PICA200 2D/3D GPU rendering | **zlib** | Linked statically at build time; attribution preserved in `NOTICE` |
| `libcurl`, `mbedTLS`, `zlib`, `libpng` | HTTPS QR downloads, TLS validation, compression, asset/icon PNG handling | **curl (MIT/X-style) / Apache-2.0 / zlib / libpng** | Linked statically from devkitPro `portlibs/3ds` (`-lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lpng`); attribution preserved in `NOTICE` |
| `BlocksDS` / `libnds` / `libfat` | Nintendo DS ARM7/ARM9 runtime for `aura-lite`, `lumen`, `twl-bridge` | **zlib / MIT** | Linked at build time; attribution preserved in `NOTICE` |
| `third_party/quirc/` | Compiled-in on-device QR frame decoding (`cam:u`) via `quirc.c`, `decode.c`, `identify.c`, `version_db.c` | **ISC** | Vendored unmodified (`third_party/quirc/LICENSE`) and compiled into `Aura.elf`; attribution preserved in `NOTICE` |
| `romfs/cacert.pem` (OpenBSD / Mozilla CA trust store) | `romfs:/cacert.pem` TLS certificate validation for HTTPS QR `.cia` downloads (SHA-256: `a386d6cea5dc81a00217d48873a56c843511e05c60c203465aab85df34565bd5`) | **MPL-2.0** (data bundle) | Bundled read-only inside `romfs`; no MPL source modifications needed |

---

## 3. GPL-3.0 / Copyleft External Ecosystem Boundary

**Hard Rule:** **Zero lines of GPL-3.0 source code may ever be copied into `aura`, `aura-core`, `aura-lite`, `lumen`, or `aura-lens`.**

Interoperability is strictly restricted to:
1. **External process/chainload invocation** (`APT_DoApplicationJump` / `hb:ldr` / `nds-bootstrap` `.ini` handoff), or
2. **Clean-room file-format / folder-layout compatibility** written from scratch using public platform specifications and `libctru` OS APIs.

| External Project | Upstream License | How Aura Interoperates | Clean-Room Boundary |
| --- | --- | --- | --- |
| `nds-bootstrap` | **GPL-3.0** | Aura stages `/_aura/ds/pending.ini` (and Aura Lite backs up `/_nds/nds-bootstrap.ini`) and hands off via `AURA_TWL_BRIDGE.nds` / Aura Lite DS-mode chainload. | **Never** copy `nds-bootstrap` source or bundle GPL objects into `aura`; external `.nds` binary executed separately. |
| `TWiLight Menu++` | **GPL-3.0** | Lens downloads [ROMList.h](https://github.com/DS-Homebrew/TWiLightMenu/blob/f40a056d1af930adbda52850f41ef9fd3f16a059/universal/include/ROMList.h) on request for DS save sizes. Aura reads it as external data. | Keep the downloaded file unmodified with its melonDS attribution. The menu executable is unnecessary. |
| `Checkpoint` | **GPL-3.0** | User SaveData backups target the interoperable `sdmc:/3ds/Checkpoint/saves/<TID> <Title>/` folder convention (ExtData is excluded in Aura). | Written 100% clean-room in Aura using `libctru` `FSUSER_OpenArchive` (`ARCHIVE_USER_SAVEDATA` only); zero Checkpoint code copied. |
| `Luma3DS` | **GPL-3.0** | Required runtime CFW providing `hb:ldr` IPC for `.3dsx` launching, exception handlers, and Rosalina/layeredFS features. | Never bundled in Aura binaries and never auto-modifies `/luma/config.ini`. |
| `GodMode9` / `boot9strap` | **GPL-3.0** / **GPL-3.0** | Downloaded on demand by the user through Aura Lens CFW Wizard with SHA-256 verification. | If any future release archive of Aura Lens bundles a GPL binary offline, the distribution **must** ship the matching GPL-3.0 `COPYING` text and complete corresponding source code or written source offer. |

---

## 4. Non-Redistributable External Assets

| Asset Source | Rule |
| --- | --- |
| **GameTDB Cover Artwork** | Fetched strictly per-user at runtime/sync time inside Aura Lens (`v0.3`). **Never** check GameTDB artwork into git repositories or redistribute cover packs in releases. |
| **Game ROMs / CIAs / Firmware Keys** | Never bundled, indexed from external stores, or fetched from unpinned URLs. Only user-owned local SD files, authenticated Push v2 transfers, and HTTPS+SHA-256 hash-pinned QR payloads are supported. |

---

## 5. Release Provenance & Distribution Inventory

> **Disclaimer:** This table records factual build, linkage, and distribution provenance for release engineering. It is provenance documentation, **not** formal legal advice or legal clearance.

| Component | Origin | License | Linkage / Distribution | Modifications | Notice / Attribution | GPL Corresponding-Source Duty |
| --- | --- | --- | --- | --- | --- | --- |
| `aura-core` | First-party (`../aura-core`, Abel Santos) | **Apache-2.0** | Header-only C++20 (`-I../aura-core/include`) compiled into `aura`, `aura-lite`, and host tests | First-party source | `aura-core/LICENSE`, `aura/NOTICE` | None (Apache-2.0) |
| `aura` | First-party (`aura/`, Abel Santos) | **Apache-2.0** | Distributed as `Aura.3dsx`, `Aura.cia`, `Aura.smdh` | First-party source | `aura/LICENSE`, `aura/NOTICE` | None (Apache-2.0; zero GPL source linked) |
| `AuraProbe.nds` | First-party (`aura/ds-probe`) | **Apache-2.0** | Standalone, read-only ARM diagnostic. See Lens `packs/PROVENANCE.json` for hashes. | First-party source | `aura/NOTICE`, BlocksDS and libnds | No external GPL code linked |
| AURA_TWL_BRIDGE.nds | Aura and modified LNH-team/pico-loader v1.7.1 | Apache-2.0 plus zlib and accompanying permissive dependencies | Lens stages the ARM7/ARM9 DSiWare binary recorded in packs/PROVENANCE.json | Console SD loader source changes and reproducible builds in twl-bridge/chainloader | aura/LICENSE, aura/NOTICE and twl-bridge/chainloader/NOTICES.txt | Runs nds-bootstrap as a separate executable |
| `aura-lite` | First-party derivative of `LNH-team/pico-launcher` (`../aura-lite`) | **Apache-2.0** / Upstream **zlib & MIT** (+ BSD / FatFs permissive) | Standalone `LAUNCHER.nds` DS flashcart binary | Altered files tracked in `aura-lite` git history & `CHANGELOG.md` | `aura-lite/LICENSE`, `aura-lite/NOTICE`, `aura-lite/licenses/` | None (permissive licenses only) |
| `lumen` / `LUMEN_SWITCHER.nds` | First-party (`../lumen`, Abel Santos) | **Apache-2.0** (+ SIL OFL 1.1 rasterized Nunito bitmaps) | Built `LUMEN_SWITCHER.nds` (`SHA-256: 7e4684f308ce98978be345bb7bae271904f755e96f62ea71f2b166cf7ee14a6a`, `lumen@33128b0` + `aura-core@c763c22`), embedded in `aura-lens` | First-party source + Pico-Loader ABI | `lumen/LICENSE`, `lumen/NOTICE` | None (Apache-2.0 + permissive SDK/font) |
| `aura-lens` | First-party (`../aura-lens`, Abel Santos) | **Apache-2.0** | macOS desktop & CLI companion (Rust + Tauri 2 + Svelte 5) embedding `LUMEN_SWITCHER.nds` | First-party source | `aura-lens/LICENSE`, `aura-lens/NOTICE` | None for `aura-lens` itself; see external packs below if bundled |
| `third_party/quirc` | Upstream Daniel Beer (`dlbeer@gmail.com`), vendored in `aura/third_party/quirc/` | **ISC** | Statically compiled C sources (`quirc.c`, `decode.c`, `identify.c`, `version_db.c`) into `Aura.elf` / `.3dsx` / `.cia` | None (verbatim vendored source) | `third_party/quirc/LICENSE`, `aura/NOTICE` | None (ISC) |
| `romfs/cacert.pem` | OpenBSD `cert.pem` / Mozilla CA trust store (`SHA-256: a386d6cea5dc81a00217d48873a56c843511e05c60c203465aab85df34565bd5`) | **MPL-2.0** (data bundle) | Bundled read-only inside `build/romfs.bin` (`romfs:/cacert.pem`) | None (verbatim PEM data bundle) | `aura/NOTICE`, `docs/LICENSING_MATRIX.md` | None (MPL-2.0 data bundle, unmodified) |
| `libctru` / `citro2d` / `citro3d` | devkitPro (`$(DEVKITPRO)/libctru`) | **zlib** | Statically linked into `Aura.elf` (`Aura.3dsx` / `Aura.cia`) | None (upstream SDK libs) | `aura/NOTICE` | None (zlib) |
| `libcurl` / `mbedTLS` / `zlib` / `libpng` | devkitPro `portlibs/3ds` | **curl (MIT/X-style)** / **Apache-2.0** / **zlib** / **libpng** | Statically linked into `Aura.elf` (`-lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lpng`) | None (upstream portlibs) | `aura/NOTICE` | None (permissive / Apache-2.0) |
| `BlocksDS` / `libnds` / `libfat` | BlocksDS / Wonderful Toolchain (`$(BLOCKSDS)`) | **zlib / MIT** (+ newlib BSD-style) | Statically linked into `AURA_TWL_BRIDGE.nds`, `LUMEN_SWITCHER.nds`, and `aura-lite` (`LAUNCHER.nds`) | None (upstream SDK libs) | `aura/NOTICE`, `lumen/NOTICE`, `aura-lite/NOTICE` | None (zlib / MIT / BSD) |
| External downloadable / runtime packs (`nds-bootstrap`, `Luma3DS`, `GodMode9`, `boot9strap`, `AKMenu-Next`, `Pico-Loader`, `YSMenu`) | Upstream community maintainers | Mixed (**GPL-3.0**: `nds-bootstrap`, `Luma3DS`, `GodMode9`, `AKMenu-Next`, `boot9strap`; **zlib**: `Pico-Loader`; upstream package terms: `YSMenu`) | Standalone releases fetched on demand via `aura-lens` (SHA-256 verified) or invoked externally via SD/IPC | None | `aura-lens/NOTICE`, `docs/LICENSING_MATRIX.md` | **Triggered only if a release archive bundles GPL binaries offline** — any such archive **must** ship matching `COPYING` text plus complete corresponding source code or written source offer |

### Release Gate Rule

Before cutting or publishing any release artifact:
1. **Block unknown-origin artifacts:** Any compiled, vendored, or bundled binary/data file without verified origin, license, and SHA-256 provenance in Section 5 must fail the release checklist until documented or removed.
2. **Enforce GPL corresponding-source offer:** Verify zero GPL objects are linked into `Aura.3dsx`, `Aura.cia`, `AURA_TWL_BRIDGE.nds`, `LUMEN_SWITCHER.nds`, `LAUNCHER.nds`, or `aura-lens`. If any standalone release bundle includes an external GPL binary (e.g., offline CFW pack), block distribution unless matching GPL-3.0 `COPYING` text and complete corresponding source or a valid written source offer accompany the release.
3. **Scope note:** This matrix and release gate record engineering provenance and distribution duties; they do not substitute for formal legal counsel review.
