# Instant Rave!

A 90s rave synth for Akai Force and MPC standalone (VST2 plugin, Gen1 armv7 and Gen2 aarch64).
Pads, stabs, synths, basses and hoovers from one sound selector, a tempo-synced 16-step chopper with
editable step levels, a user preset bank and a browser editor to load your own samples.

![Instant Rave! main page](docs/screenshot.png)

## Features
- 160 factory sounds (pads, stabs, analog synths and basses) and 12 HOOVER patches (MUTATOR engine).
- Main page: CUTOFF, ATTACK, RELEASE, SPACE (reverb), TUNE, DRIVE and OUTPUT on the Q-Links.
- CHOPPER: 16-step gate synced to the project tempo, with swing, gate length, division (1/4 to 1/32) and 6 patterns.
  Tap a step to switch it off or back on; STEP and STEP LEVEL (also on Q-Links 5 and 6) set any step from 0 to 100.
  It follows the MPC/Force song position and tempo while the song plays; when stopped it starts on step 1 with the first note.
- SAVE: your own presets in a USER bank (plain text `.rgp` files), including the chopper and its steps.
- Program Change selects sounds (bank select CC0 for the higher banks). CC0 16-23 + PC picks the sound by its slot in the
  PRESET menu: slot = (CC0 - 16) x 128 + PC. A Program Change for the sound already playing is ignored, so the knobs keep
  their settings when a clip sends it on every loop.
- `editor/en/Instant Rave! Editor.html`: a Chrome page that adds your own audio (WAV, AIFF, MP3, FLAC...) to the
  plugin folder, detects the root note, and edits or deletes user presets.
- 12 example presets ("EX ...") in the USER bank.

| Chopper | Library |
|---|---|
| ![](docs/chopper.png) | ![](docs/library.png) |

## Install
Download the zip for your machine from [Releases](../../releases):
- `Instant-Rave-<version>-mpc-armv7.zip`: Gen1 (Force, MPC Live / Live II, One, X, Key 61). Runs on a Force. The chopper sync (2.5.2) and the sounds picked by menu slot (2.5.3) have only been tested off the device so far.
- `Instant-Rave-<version>-mpc-aarch64.zip`: Gen2 (MPC Live III, One and Key 37 2nd generation). Not tested on hardware yet.

Install it with the OpenMPC Plugin Manager, or copy the `portable/35tr4m0n10 - VST - Instant Rave!` folder into
`VST2 Plugins` on a USB stick or the internal drive (MPC OS 3.10.1 or later, External Plugin Support on).
See `INSTALL.md` inside the zip.

The HOOVER engine is CPU heavy (4x oversampled): with many notes held it can glitch.

## Build
Uses the [Open MPC](https://github.com/open-mpc/mpc-vst-plugins) tools (Docker + qemu):
```
cd vst-en          # English screen (vst/ is the Spanish one)
<mpc-vst-plugins>/tools/test_port.sh vst.json
<mpc-vst-plugins>/tools/build_port.sh vst.json all     # build/rave93.so (armv7) and build/aarch64/rave93.so
python3 ../tools/make_bg.py . en                       # regenerate the page backgrounds (Spanish: no "en")
```
`src/mpc_engine.cpp` is the MPC adapter (sound banks, chopper, user presets, state; the layer code is kept but
disabled with `HAS_LAYERS 0`);
`src/engine.cpp` is the RAVE 93 Native engine and `src/mutator/` the MUTATOR engine.

## Credits
- Original idea and sounds: **Ross Fader**. Original RAVE 93 firmware: https://github.com/RossFader93/rave93
  (based on FOMA, https://github.com/konsumer/foma). RAVE 93 Native v0.4.1 and the MUTATOR engine:
  https://github.com/RossFader93/rave93-vst3 (GPL-3.0-only). Their engine code is used unchanged except for
  small performance caches in `src/mutator/engine.cpp`, marked "Instant Rave!".
- MPC/Force port, screen, chopper, banks and editor: **35tr4m0n10**.
- Build tools and VST2 wrapper: Open MPC.
- Label font: Titillium Web (SIL Open Font License, `vst/fonts/OFL-TitilliumWeb.txt`).

Instant Rave! is not an official product of Ross Fader, M-VAVE or Akai.

## License
GPL-3.0-only (see `LICENSE`).
