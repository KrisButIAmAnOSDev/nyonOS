#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/build/ports/tcc"
BIN="$HERE/tcc.bin"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -f "$SRC/tcc.c" ]; then
    echo "tcc: no source at $SRC" >&2
    exit 1
fi

export PATH="$TOOLCHAIN/bin:$PATH"
cd "$SRC"
x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 \
    -DTCC_TARGET_X86_64 \
    -DCONFIG_TCC_CRTPREFIX='"/usr/lib"' \
    -DCONFIG_TCC_LIBPATHS='"{B}:/usr/lib:/lib"' \
    -DCONFIG_TCCDIR='"/usr/lib/tcc"' \
    -DCONFIG_TCC_SYSINCLUDEPATHS='"/usr/include"' \
    -DCONFIG_TCC_ELFINTERP='"/usr/lib/ld.so"' \
    -L"$SYSROOT/usr/local/lib" tcc.c -o "$BIN" \
    -ldl -lc \
    -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
x86_64-nyonos-strip "$BIN" -o "$BIN.stripped"
mv "$BIN.stripped" "$BIN"

echo "$BIN"
