#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/build/ports/lua"
BIN="$HERE/lua.bin"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -x "$TOOLCHAIN/bin/x86_64-nyonos-gcc" ]; then
    echo "lua: no nyonOS toolchain at $TOOLCHAIN" >&2
    exit 1
fi

if [ ! -f "$SRC/onelua.c" ]; then
    mkdir -p "$ROOT/build/ports"
    rm -rf "$SRC"
    echo "lua: cloning v5.4.7 into build/ports/lua" >&2
    git clone --quiet --depth 1 --branch v5.4.7 https://github.com/lua/lua.git "$SRC"
fi

if [ ! -f "$BIN" ] || [ "$SRC/onelua.c" -nt "$BIN" ]; then
    export PATH="$TOOLCHAIN/bin:$PATH"
    cd "$SRC"
    x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 -DNYONOS \
        -L"$SYSROOT/usr/local/lib" onelua.c -o "$BIN" \
        -lm -ldl -lc \
        -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
    x86_64-nyonos-strip "$BIN" -o "$BIN.stripped"
    mv "$BIN.stripped" "$BIN"
fi

echo "$BIN"
