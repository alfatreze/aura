# Aura DEV updates

## First installation

Install Aura 0.4.0-dev.2 (CIA title build 2) with FBI from SD → cias → Aura.cia. Open the HOME Menu icon to record the running build. Older installations lack the update reader. Keep the existing title and SD data in place. The helper requires Luma's default Homebrew Launcher wrapper installed on SD (000400000D921E00). If that wrapper is missing or remapped, use FBI for the upgrade. The DS bridge has its own update procedure.

## Subsequent upgrades

- **Card** — Copy the update from Lens. Open Aura from HOME Menu. After library initialization and recovery checks, press A to review or B for later.
- **Air Sync** — Pair Lens with the running native app. If a newer build is available, choose Send update. Accept the transfer, then close Air Sync to review the update. Pair again after reboot for a live version check.
- **Wi-Fi** — Tap Update in System & Diagnostics. The app reviews an existing newer package first. Otherwise it fetches the signed DEV package over HTTPS. This requires a published, publicly readable Aura.aup asset under the aura-lens DEV release. No network request runs on normal startup.

The review action launches the helper from Aura's RomFS through the default Homebrew Launcher title. Confirm the target build in the helper with A. B defers installation. Keep power connected. The helper rechecks native identity, build order, Guest Lock, pending installations, SHA-256, title metadata, battery and free space. It invokes the existing SD installer and requests a return to the native title after verifying the installed version. No pre-deletion of the current application is attempted.

## Recovery

A failed transfer can be retried after reviewing the destination. Restart Aura to review a pending Air Sync package. Valid packages are protected. A damaged Air Sync package can be replaced after explicit confirmation and verification. Keep recovery backups until the installed build has been confirmed. An interrupted install can leave an outstanding title import. Review the Installer recovery screen first. If Aura will not start, use the known-good CIA from Lens in FBI. No automatic rollback or power-loss guarantee is implied. Do not remove profiles, title directories or saves.

The three reserved files are `/_aura/update/card.aup`, `air.aup` and `web.aup`. The highest authenticated build above the current version wins. Stored status is a bounded local observation in `/_aura/update/status.txt`. A successful transfer does not prove installation. Only the installed native process can issue a running receipt through this code path. A user can edit an SD receipt, so it is only a display hint. The updater independently queries AM before installation. It never trusts a receipt as approval.

## DEV signing

The envelope contains a 256-byte little-endian header, RSA-2048/SHA-256 signature over the header, then the exact CIA. The header includes an 8-byte channel marker, 64-bit title ID, 16-bit build, 32-bit length, SHA-256, 32-byte version, 160-byte release summary and 10 zero bytes. The CIA is limited to 15 MiB. The public key is pinned in the app and helper. Keep the matching private key outside source control, packages and support exports. Back it up securely before sharing any build. Use a separate production signing trust root and endpoint before promotion.

For each release, advance AURA_VERSION and AURA_TITLE_BUILD in Makefile, change the summary in updater/package.py and synchronize the release constants and previous file hashes in Lens. Never reuse a build number for a different published payload.

```sh
make -j4 dev-update AURA_DEV_KEY="$AURA_DEV_KEY"
python3 updater/package.py --verify
sh tests/check_update.sh
sh tests/check_secure_air.sh
make -f Makefile.host test
```

Refresh the Lens inventory using scripts/arm-resources.py --refresh --compare in the Lens worktree. Only distribute Aura.aup alongside the matching CIA after release review.

## Hardware checks before public distribution

Use backed-up test cards on original and New 3DS systems. Compare startup, library scrolling, game launch, profile save isolation and playtime before and after the upgrade. Confirm the default wrapper handoff, SD install over the older title, return to HOME Menu Aura, receipt on next boot and live Air Sync version. Test cancel, low battery, low space, missing wrapper, corrupt packages, duplicate delivery, interrupted downloads and recovery from an existing pending import. Exercise the actual hosted DEV asset and certificate chain. Host tests do not emulate AM, APT, Luma, physical SD removal or power loss.
