# GAWD Sample HD v1.1.0 — CRATE Edition

Release record for the approved v1.1.0 binaries. ARM32 and ARM64 binaries were reproduced byte-for-byte on the developer’s Docker machine. Catalog validation passed locally; listing approval is not yet claimed.

Standalone sampler by FIGUEROA, based on PotentialWax. Includes direct chopping, CRATE browsing, Smart Shuffle, undo/redo, waveform navigation and per-chop sound controls. MIT licensed; retains PotentialWax and third-party notices. No audio samples are bundled.

## CPU benchmark — WARN

MPC Key 37, 128-sample blocks at 44.1 kHz; the supplied v1.1.0 ARM32 binary reported 1,680 parameters, 2.2 ms opening time, 16.1% worst p99, 45.2% worst block, 14.4% maximum trigger block and 0.0% background-thread CPU. Worst block occurred during idle; highest p99 occurred in Q-Link sweep. All reported audio peaks were zero, so this is not a loaded-sample polyphony stress test. The benchmark's architecture warning was followed by an ELF inspection confirming ARMv7 Cortex-A9 hard-float. AArch64 binary structure was also inspected; Gen2 hardware is untested.

Benchmark ARM32 SHA-256: `c158daacc1a182a0167dff7902fda53738cc28e936c147da23031cba25affd28`.

Original manual installer SHA-256: `2abbd4fdd0a77d94bda643cb4a6994dc57d1e8411a47ca9fc4d9abd2e69e6bad`. Validated ARMv7 catalog package SHA-256: `1ef20c3db924b52e93ddac30cd25195739de7f23c17e82b0c8ec5ae688bc576c`. Local checker: `OK: gawd-sample 1.1.0 (0 warnings)`.
