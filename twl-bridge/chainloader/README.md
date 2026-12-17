# Aura TWL Bridge SD loader

This directory contains a modified version of the [LNH team's Pico Loader v1.7.1](https://github.com/LNH-team/pico-loader/tree/ad2055669b1d5e115d9261c83dc7be3e09a5f2b6). See [NOTICES.txt](NOTICES.txt) for the zlib notice and dependency terms. The upstream project and Gericom retain their respective copyrights.

The two embedded images boot only the homebrew release of nds-bootstrap from console SD. The source patch removes the external loader lookup, soft-reset path, retail patch commands, DLDI setup, multiboot and reboot stub from the active boot path. The console SD mount, ARM7/ARM9 handshake, TWL memory configuration and homebrew ABI remain. ARM7 places a single NUL-terminated `sd:/_nds/nds-bootstrap-release.nds` in the command line. The selected game and save paths travel in the journaled INI.

The bridge does not install nds-bootstrap. Lens downloads it separately when absent. Existing legacy loader files remain untouched. Only the optional read-only storage test checks for flashcart markers.

## Build and verification

From the Aura repository root, run `make -C twl-bridge -j4` with BlocksDS, Python 3 and shasum installed. This offline build checks the pinned stage hashes before linking. It then verifies the HAUL DSiWare header, section sizes, VRAM entry point, alignment, embedded image bytes and command-line target. To inspect an existing build, run `python3 twl-bridge/chainloader/verify.py` with the optional path to the bridge file.

To reproduce the images, run `twl-bridge/chainloader/rebuild.sh`. This requires network access to GitHub and checks both Git revisions before applying [console-sd.patch](console-sd.patch). It builds only the two stages in a disposable directory and compares them byte for byte with the checked-in copies. The reference build used BlocksDS 1.24.0 and GNU Arm Embedded GCC 16.2.0 under Wonderful Toolchain. Set BLOCKSDS if the SDK is installed elsewhere.

- pico-loader revision `ad2055669b1d5e115d9261c83dc7be3e09a5f2b6`
- libtwl revision `55ffbc9e45b27d44cfee4404caac5fda19d4b8cc`
- nds-bootstrap v2.17.0 executable SHA-256 `39a3a5e62ea8d1f700c3735199424b1acdd0ccfcfcd31d61bc69984cb2e10b4c`

## Hardware validation

Follow [the setup and recovery procedure](../../docs/AURA_TWL_BRIDGE_SPIKE.md) on a backed-up console SD. Install the rebuilt bridge even when the previous bridge already has the HAUL title ID. Test cold launch with no Slot-1 card or Pico Loader files. Verify a disposable DS game reaches its title screen, writes the selected profile save and restores the original INI after reopening Aura. Repeat with a flashcart inserted and check that choosing the SD route still uses that same profile. A host test cannot confirm the TWL handoff.
