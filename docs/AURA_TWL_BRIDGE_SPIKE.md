# DS launch preview

This experimental build needs a physical console test. Use a backed-up card and a spare game save for the first run.

## One-time setup

1. On a 3DS already running Luma3DS, connect the console SD to Lens DEV. Select Software → DS game support. Select a route, then prepare the SD.
2. On the console, open GodMode9. Select 0:/_aura/AURA_TWL_BRIDGE.nds and use NDS image options → Build CIA from file. This is the Aura helper, never the game file.
3. In FBI, check that the resulting CIA in /gm9/out has the expected title ID 000480044841554C before installing it. Stop if that ID already belongs to another title.
4. Install /cias/Aura.cia to update the HOME Menu app or run the updated /3ds/Aura/Aura.3dsx from Homebrew Launcher.
5. Copy a supported DS game to /roms/nds via Lens or Air Sync. Launch the game from Aura. TWiLight Menu++ is unnecessary.

## Routing and player data

The console preference is stored in /_aura/ds/route.txt. When Slot-1 holds a DS card, ask offers Aura on A and the inserted card on X. Card preference reverses these actions. Aura preference skips the prompt. B cancels. Without a DS card, the SD game is the only route.

Slot-1 can be a retail game. Aura opens the inserted card and cannot see its filesystem or forward a game selection to arbitrary flashcart firmware. On a flashcart running Aura Lite, choose the player and game there.

Aura resolves the SD save using the active player and slot. The owner uses a sibling .sav, .sav1, .sav2 or .sav3. Other players use their own /_aura/p/<uid>/nds directory and a game code plus the canonical ROM path hash. Moving a ROM can therefore change which save is found. Back up before moving games. For an existing saves/Game.sav, close the game, back up the original and copy it beside Game.nds only if the owner has no save there already.

Lens → Profiles → Sync profiles pairs players. Select which main saves to copy and in which direction. Other slots, active player selection and PINs stay local. Save files cannot be merged. Sync before changing devices and after closing the game.

## Handoff and recovery

Aura verifies the mounted ROM and installed HAUL title and prepares a single-use request at /_aura/ds/pending.ini. The DSiWare bridge claims it, stages the global nds-bootstrap settings with a journal and starts the external release binary using the embedded ARM7 and ARM9 stages in DSi SD mode. Aura restores the prior settings on its next start. Local bridge failures attempt immediate recovery. External edits are preserved.

The bridge boots only `sd:/_nds/nds-bootstrap-release.nds`. Its console SD loader is built into the bridge. Lens does not install any separate Pico Loader files for this route and leaves legacy copies untouched. The read-only Slot-1 diagnostic still recognizes the original flashcart markers. After upgrading from a previous build, install the new bridge CIA even if the old title ID is already present. The same title ID identifies both versions.

Lens verifies the v2.17.0 release download and its extracted executable. It preserves any existing compatible shared release. For an existing file, the bridge and Lens check the homebrew identifier and section bounds. This compatibility check cannot establish authorship or prove a successful boot. Keep a backup of any existing shared bootstrap before replacing it yourself.

Lens downloads the unmodified melonDS save-size table from DS-Homebrew/TWiLightMenu revision f40a056d1af930adbda52850f41ef9fd3f16a059 as a data file and checks its SHA-256. No menu code is linked into Aura. Unknown sizes require an existing save. Existing saves are never expanded automatically.

## Launch records and statistics

Each launch request carries a session ID and is claimed once. The bridge verifies the session, ROM and save paths against the latest launch record. Requests older than 90 seconds or from a future clock are rejected. The deferred libctru jump does not return a success result to Aura. Reopening Aura clears an unclaimed request. Holding X while opening the bridge bypasses the request and opens the read-only storage test. Reopen Aura to clear a pending request before using the bridge again.

The per-profile launch count records accepted launch preparations. It cannot prove the game reached its title screen. Aura preserves imported play minutes and does not infer a session duration from the time until the next boot. That interval can include unrelated games or time with the console off.

## Hardware checks still required

- Verify the CTR and TWL clocks agree, test an expired or aborted request, and confirm the flashcart probe still distinguishes the two volumes.
- Verify GodMode9 conversion, bridge installation and cold start from both Aura entry points.
- With no cartridge, launch twice and confirm progress in the same slot. Repeat under a second player and check owner data remains unchanged.
- Start with a pre-existing global INI. Reopen Aura and compare its restored bytes. Repeat without an INI.
- Insert a DS flashcart and check A, X, B, card removal, and the active player in Aura Lite. Repeat with a retail DS game and a 3DS game.
- Compare matching profiles in Lens, copy a test main save and recheck both devices. Test diverging saves and a mismatched revision.

## DSpico read-only experiment

Build with make -C ds-probe and make -C twl-bridge. The two binaries share one reader. A standalone launch from the flashcart can inherit a DLDI driver. A console launch from an installed bridge usually lacks one. This test deliberately measures what the launch environment exposes. It does not initialize a cold cartridge with a private driver or perform raw bus commands. A failed console test alone cannot establish that a dedicated adapter would fail.

With both cards in the same 3DS, run AuraProbe.nds from the flashcart, then run the installed updated bridge directly from HOME with X held down. Start with no pending launch request. The first test checks directories and boot markers. Press A after a stable, distinct DSpico result in TWL mode to compare games and main saves. The scan covers the top level of /roms/nds and /nds. It uses unique matching DS headers including revision, skips guest, legacy and ambiguous paths and checks adjacent main saves only. Press B to cancel. A change to the roots invalidates the result. It prints a code and creates no files. The first path needs DSi mode to see the console SD. Enter both codes in Lens DEV under Help & diagnostics. A missing driver or DS-only mode is a useful result.

D1 codes contain flags and CRC-8 with seed D1 and polynomial 07, high byte first. Bits 0 to 9 mean bridge entry, TWL mode, readable Slot-1 driver, PICO driver ID, console root, cart root, console FIRM marker, cart loader marker, distinct volumes and repeatable read. No byte values from the media are exported. The checksum catches transcription mistakes and does not authenticate a device.

A positive test requires two matching samples, TWL mode, a readable Slot-1 driver, boot.firm on sd and _pico/picoLoader7.bin on fat with neither matching path present on the other card. A card with both sets of markers is inconclusive. The alternative _picoboot.nds marker can indicate a readable cart but is insufficient for a positive dual result. Cached reads can satisfy this check. Repeat after a cold start and test a retail cartridge as a negative control. No result authorizes writing or syncing saves.

The official DSpico DLDI driver identifies itself as PICO in LNH-team/dspico-dldi, source/dldi_header.s. GodMode9i's separate flashcart initialization path is a reference for a future cold-start adapter. This experiment does not include that code.
