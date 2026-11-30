#!/usr/bin/env bash
set -euo pipefail
P=$(cd "$(dirname "$0")" && pwd)
K=$(cd "${1:?Provide patched toolkit directory}" && pwd)
PY=${PYTHON:-python3}
[ "$(git -C "$K" rev-parse HEAD)" = 2c944cc147b5d079293b9ae6334d9a576604931b ] || { echo 'Toolkit commit differs'; exit 1; }
git -C "$K" diff --binary HEAD | cmp - "$P/patches/toolkit.patch" || { echo 'Toolkit patch differs'; exit 1; }
cd "$P"
mkdir -p vst/build
gcc -O2 -I "$K/tools/vendor/force-shadow/tools" -o vst/build/shadow_art "$K/tools/shadow_art.c" -lm
"$PY" shared/looks/build_looks.py "$P/vst" "$K"
cmp release/params.h vst/build/params.h
cp "$K/wrapper/vst2_wrap.c" vst/build/vst2_wrap.c
common=(-O2 -fPIC -shared -fvisibility=hidden -std=gnu11 -I src -I vst/build -I "$K/wrapper" src/wax.c vst/build/vst2_wrap.c -lm -lpthread -Wl,--no-undefined -Wl,-s)
"$PY" -m ziglang cc -target arm-linux-gnueabihf.2.31 -mcpu=cortex_a9 -mfpu=neon "${common[@]}" -o vst/build/gawdsample.so
"$PY" -m ziglang cc -target aarch64-linux-gnu.2.31 -mcpu=cortex_a55 "${common[@]}" -o vst/build/gawdsample-arm64.so
(cd vst/build && sha256sum -c ../../release/SHA256SUMS)
echo 'Both original release binary checksums match.'
