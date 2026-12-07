#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
HDR="$ROOT/build/ports/miniaudio.h"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -f "$HDR" ]; then
    echo "miniaudio: downloading header" >&2
    mkdir -p "$ROOT/build/ports"
    curl -fsSL -o "$HDR" https://raw.githubusercontent.com/mackron/miniaudio/master/miniaudio.h
fi

export PATH="$TOOLCHAIN/bin:$PATH"
"$TOOLCHAIN/bin/x86_64-nyonos-gcc" --sysroot="$SYSROOT" -O2 \
    -I"$ROOT" -I"$ROOT/src/abi" -I"$ROOT/src/user" \
    -DMA_NO_DEVICE_IO -DMA_NO_THREADING \
    "$ROOT/src/user/mp3test.c" -o "$ROOT/src/user/bin/playfile" \
    -lm -L"$SYSROOT/usr/local/lib" \
    -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
"$TOOLCHAIN/bin/x86_64-nyonos-strip" "$ROOT/src/user/bin/playfile" \
    -o "$ROOT/src/user/bin/playfile.stripped"
mv "$ROOT/src/user/bin/playfile.stripped" "$ROOT/src/user/bin/playfile"

"$TOOLCHAIN/bin/x86_64-nyonos-gcc" --sysroot="$SYSROOT" -O2 \
    -I"$ROOT" -I"$ROOT/src/abi" -I"$ROOT/src/user" \
    -DMA_NO_DEVICE_IO -DMA_NO_THREADING \
    "$ROOT/src/user/nyonsound.c" -o "$ROOT/src/user/bin/nyonsound" \
    -lm -L"$SYSROOT/usr/local/lib" \
    -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
"$TOOLCHAIN/bin/x86_64-nyonos-strip" "$ROOT/src/user/bin/nyonsound" \
    -o "$ROOT/src/user/bin/nyonsound.stripped"
mv "$ROOT/src/user/bin/nyonsound.stripped" "$ROOT/src/user/bin/nyonsound"

echo "built playfile + nyonsound"
