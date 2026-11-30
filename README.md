# GAWD Sample HD — CRATE Edition

A standalone sample-chopping instrument for Akai MPC, developed by **FIGUEROA** and derived from [PotentialWax by PotentialBreaks](https://github.com/PotentialBreakfast/mpc-vst-potentialwax).

## v1.1.0

- Direct sample chopping, 32 chop slots across two pad banks, and waveform navigation.
- Per-chop pitch, time stretch, volume, attack and release.
- Reverse, half-speed, filter, Smart Shuffle, pad lock (protect selected chops from shuffle), undo and redo.
- CRATE sample browsing, search, favorites, recent files and preview.
- SAVE PADS and SAVE KIT for transferring your own chops into native MPC workflows.

The v1.1.0 distribution has 1,680 parameters. Dedicated A/B/C/D variation parameters are not included in this binary. No bundled audio samples or factory programs are supplied.

## Screenshots

Native 1280 × 800 captures from MPC Key 37 running v1.1.0.

### PLAY

![GAWD Sample PLAY page](screenshots/play.png)

### CHOP

![GAWD Sample CHOP page](screenshots/chop.png)

### CRATE

![GAWD Sample CRATE page](screenshots/crate.png)

## Installation

Requires MPC OS 3.10.1 or later. Download the published Akai-format release asset, extract it, and copy the entire `FIGUEROA - VST - GAWD Sample` folder into `VST2 Plugins` on the root of the chosen drive. Enable External Plugin Support in the MPC preferences and restart. Load GAWD Sample as an external instrument. Once available in OpenMPC's catalog, the Plugin Manager is another installation option. Do not install the same plugin twice.

The plugin has ARMv7 and AArch64 builds. Gen1 MPC Key 37 testing was reported by the developer; Gen2 hardware testing is not claimed. See [release notes](RELEASE-NOTES.md) for the CPU WARN result and its limits.

## Storage

The plugin uses its own `GAWDSample` data directory on the relevant drive. SAVE KIT defaults to `GAWDSample/Kits`; an optional `GAWDSample/kit-folder.txt` can select a different destination. It does not use PotentialWax's directory by default.

## Build and license

See [BUILD.md](BUILD.md). The inherited code is MIT licensed; retain `Copyright (c) 2026 PotentialBreaks` and the full permission notice in [LICENSE](LICENSE). See [THIRD_PARTY.md](THIRD_PARTY.md) for the toolkit, decoders and fonts. The empty SAVE KIT program template is inherited from PotentialWax and its generation script is included. Thanks to PotentialBreaks and the OpenMPC toolkit contributors.
