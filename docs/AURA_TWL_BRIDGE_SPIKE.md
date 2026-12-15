# Week-1 Real-Hardware Spike: Aura TWL Bridge & Aura Lite `nds-bootstrap` Backend

**Status:** Scoped for Week 1 (replaces hard-coded TWiLight Menu++ chainloading removed in v0.1).  
**Owner:** Aura / Aura Lite Ecosystem  
**Applies to:** `ds-ecosystem/aura` (3DS host launcher) & `ds-ecosystem/aura-lite` (DS/TWL shell)

---

## 1. Why TWiLight Chainloading Was Removed in v0.1

In early drafts, launching an SD `.nds` ROM from Aura overwrote global `/_nds/nds-bootstrap.ini` in place and attempted to APT-chainload TWiLight Menu++ (`0004800554574C44`). That created two unacceptable failure modes:
1. Destructive clobbering of any existing TWiLight Menu++ / `nds-bootstrap` settings on the user's SD card without backup/restore.
2. Broken UX when TWiLight Menu++ is not installed — violating Aura's goal of being a clean, self-contained launcher.

In **v0.1**, Aura writes only its own isolated config (`/\_aura/nds-bootstrap.ini`) cleanly and refuses destructive global writes. **Week 1** validates the native handoff architecture on real Old 3DS / New 3DS / 2DS hardware before coding v0.2.

---

## 2. Architecture Under Validation

```text
  [Aura (CTR 3DS App)]
     │ writes sdmc:/_aura/twl_launch.ini (ROM path, save slot, wide/AP flags)
     │ aptSetChainloader(AURA_TWL_BRIDGE_TID, MEDIATYPE_NAND)
     ▼
  [Aura TWL Bridge (.cia, UniqueId 0x48004..., Headless DSiWare)]
     │ 1. Checks & backs up existing /_nds/nds-bootstrap.ini -> /_aura/backups/nds-bootstrap.ini.bak
     │    if not already backed up for active session.
     │ 2. Renders isolated nds-bootstrap.ini + invokes nds-bootstrap.nds (SD card)
     │    OR boots /_aura/lite_3ds.nds (Aura Lite w/ nds-bootstrap backend fallback).
     ▼
  [nds-bootstrap] ──(Exit / Soft-Reset)──► [Aura TWL Bridge restores ini & returns to Aura CTR]
```

### Dual Fallback Path
1. **Direct Headless Bridge (`nds-bootstrap`)**: Zero external UI flashes — boots directly from Aura CoverFlow into the DS game via `nds-bootstrap-release.nds` / `nds-bootstrap-nightly.nds`.
2. **Aura Lite DS-Mode Fallback (`aura-lite`)**: Gain an `nds-bootstrap` loader backend alongside `pico-loader` in `aura-lite` when running under CTR SD (`sdmc:/_nds/nds-bootstrap*.nds`) so users wanting per-game cheats, AP DB toggles, or DS-mode theming get the full Sakura-inspired DS menu without leaving the Aura family.

---

## 3. Week-1 Verification Checklist (Real Hardware)

| Test Case | Old 3DS / 2DS | New 3DS / 2DS XL | Pass Criteria |
| --- | --- | --- | --- |
| DSiWare TWL TitleId boot (`aptSetChainloader` CTR → TWL) | [ ] | [ ] | Bridge boots in <1.5s from `Aura.cia` AND `Aura.3dsx` |
| Non-destructive `/_nds/nds-bootstrap.ini` backup & restore | [ ] | [ ] | Original TWiLight `.ini` matches byte-for-byte after exit |
| `nds-bootstrap` card-less ROM launch + `.sav` routing to `/_aura/saves/` | [ ] | [ ] | Saves land cleanly without overwriting TWiLight `/saves/` |
| Widescreen cheat / TWL_FIRM patch toggle | [ ] | [ ] | `TwlBg.cxi` widescreen applies when enabled and Luma game patching is active |
| Aura Lite (`nds-bootstrap` backend) manual browse launch | [ ] | [ ] | Launches from Bridge or standalone DS mode & detects SD cleanly |

---

## 4. Open Technical Questions to Settle in Week 1

1. Confirm whether `nds-bootstrap` `UNLAUNCH` / `HB_RETURN` arguments cleanly return to a CTR Title ID (`000400000A0A0000`) or require `Aura TWL Bridge` to restore `/_nds/nds-bootstrap.ini.bak` inside the next Aura CTR boot (`LoadLibrary` startup sweep).
2. Benchmark TWL bridge `.cia` size (<2 MB DSiWare NAND footprint) and validate minimal SRL header + `libnds` FatFs SD init time on Luma3DS v13.x.
