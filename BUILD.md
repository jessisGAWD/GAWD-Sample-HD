# Building GAWD Sample HD v1.1.0

## Dependencies

Linux (original build used Docker), GCC, Git, Python 3, ziglang (recorded environment: 0.17.1), Pillow, NumPy, Playwright and Chromium. Install Python dependencies in a virtual environment. Original toolkit commit: `2c944cc147b5d079293b9ae6334d9a576604931b`. Original Akai SDK commit: `e78bad508a305a92443758eb2bc8b428e9e7a687` (needed for manual Akai packaging, not the binary build).

```sh
git clone https://github.com/open-mpc/mpc-vst-plugins.git toolkit
git -C toolkit checkout 2c944cc147b5d079293b9ae6334d9a576604931b
git -C toolkit apply /absolute/path/to/GAWD-Sample-HD/patches/toolkit.patch
```

From this source directory, run:

```sh
bash build-verify.sh /absolute/path/to/toolkit
```

This regenerates the skin and parameter header, checks the header against the stable reference, copies the patched wrapper into `vst/build` so its quoted includes resolve against the intended generated header, and compiles both architectures. Do not use `-ffast-math`: the original approved release was built without it, regardless of the inherited `vst.json` cflags. The two final compiler commands with the isolated wrapper reproduced the original binary SHA-256 hashes on the developer's Docker machine. The consolidated script is derived from those commands; run it end to end in a clean environment to independently verify. Do not change UID `GdS1` or reorder parameters.

## Artwork and packaging

All source art and generation scripts are included. Generated shadow filenames and corresponding TUI resource IDs can differ between builds even with identical image contents. `release/approved-skin.zip` contains the exact shipped Plugin Skins tree from the original manual Akai installer, as a reference snapshot. For exact release artwork, replace the generated `Plugin Skins` folder with the snapshot's `Plugin Skins` folder; do not replace the generated plugin-list entry or other package metadata. Use the matching verified ARM32 binary for the catalog, and the separately verified AArch64 binary for supported manual installs. Gen2 hardware has not been tested.

The original OpenMPC `release.py` generated the ARMv7 package. The catalog candidate preserved its payload and corrected the two `mpc-plugin.json` manifests (repo `jessisGAWD/GAWD-Sample-HD`, CPU WARN results) and their internal checksums. The local catalog checker passed with zero warnings. To create another release use the current OpenMPC packaging instructions and check the actual asset with `catalog_check.py --catalog --expect-id gawd-sample --expect-repo jessisGAWD/GAWD-Sample-HD --require-portable`. Record its actual SHA-256; do not reuse a hash for a different ZIP.
