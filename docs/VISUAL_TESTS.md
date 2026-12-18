# Handheld visual regression tests

Run the following from the Aura repository with the host C++20 toolchain, ASan, UBSan, Python 3.8+ and the sibling aura-core headers. The regular host test target also runs these checks.

    make -f Makefile.host visual-test

Open **tests/build/visual/index.html** to review each 400 × 240 top screen above its 320 × 240 touch screen. A change to either image shows the current pair alongside the previous pair and fails the test. The test also rejects missing, unreadable or obsolete baselines, invalid coordinates, offscreen text and unexpected render targets.

## Coverage

| Fixture | What to inspect |
| --- | --- |
| Empty library | Setup instructions and disabled actions |
| 351 titles | UTF-8 title truncation, last partial row, selected tile and unused cell |
| No matches | Search feedback and Show all |
| Eight profiles | Long player name, high contrast, active profile and PIN status |
| PIN prompt | Masked entries, clear, cancel and isolation from background touches |
| Save recovery | Selecting a recipient previews the choice. Only explicit assignment submits it. |
| Interrupted installs | Taps outside the recovery banner leave pending imports alone |
| Update review | Version transition, wrapped notes and button hints |

The fixture drives the production controller, renderer and stylus handler with synthetic data. It checks state after taps, including edge misses. It runs in a temporary working directory without a card, real user data, device services or an emulator.

## Reviewing an intentional change

1. Inspect the failed comparison and verify both screens. Fix unexpected changes before refreshing anything.
2. Run the following to accept the reviewed images and repeat the complete host suite.

       make -f Makefile.host visual-update
       make -f Makefile.host test

3. Include the affected files in **tests/visual/expected** with the corresponding code change. Remove obsolete images explicitly when retiring a fixture. The generated gallery stays in the ignored build directory.

## Limits

The test translation unit compiles the handheld branch of the production renderer against a recording Citro2D adapter. Images are deterministic SVG draw geometry at 1/16-pixel precision, compared after decompression. Text uses fixed surrogate advances for fitting. The browser supplies the preview typeface. Translucent multicolor triangles use an average preview color while the comparison retains every vertex color.

The fixtures force texture cache misses to exercise fallback art, freeze time and use the left eye in 2D. Verify console fonts, real cover textures, stereo, animation timing, physical controls and GPU output separately on hardware. Recovery actions stop at the request flags so the test never installs a title or moves a save.
