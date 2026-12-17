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

Aura verifies the mounted ROM and installed HAUL title and prepares a single-use request at /_aura/ds/pending.ini. The DSiWare bridge claims it, stages the global nds-bootstrap settings with a journal and starts the external release binary via Pico Loader in DSi SD mode. Aura restores the prior settings on its next start. Local bridge failures attempt immediate recovery. External edits are preserved.

The release loader lives in /_nds/nds-bootstrap-release.nds. Pico Loader is private to /_aura/ds. Lens downloads the unmodified melonDS save-size table from DS-Homebrew/TWiLightMenu revision f40a056d1af930adbda52850f41ef9fd3f16a059 as a data file and checks its SHA-256. No menu code is linked into Aura. Unknown sizes require an existing save. Existing saves are never expanded automatically.

## Hardware checks still required

- Verify GodMode9 conversion, bridge installation and cold start from both Aura entry points.
- With no cartridge, launch twice and confirm progress in the same slot. Repeat under a second player and check owner data remains unchanged.
- Start with a pre-existing global INI. Reopen Aura and compare its restored bytes. Repeat without an INI.
- Insert a DS flashcart and check A, X, B, card removal, and the active player in Aura Lite. Repeat with a retail DS game and a 3DS game.
- Compare matching profiles in Lens, copy a test main save and recheck both devices. Test diverging saves and a mismatched revision.
