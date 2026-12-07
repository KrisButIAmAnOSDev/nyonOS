#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/build/ports/micropython-1.24.0"
ARCHIVE="$ROOT/build/ports/micropython.tar.gz"
BIN="$HERE/micropython.bin"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -x "$TOOLCHAIN/bin/x86_64-nyonos-gcc" ]; then
    echo "micropython: no nyonOS toolchain" >&2
    exit 1
fi

export PATH="$TOOLCHAIN/bin:$PATH"

if [ ! -f "$SRC/py/mpconfig.h" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "micropython: downloading v1.24.0" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://github.com/micropython/micropython/archive/refs/tags/v1.24.0.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

if grep -q 'shared/libc/printf.c' "$SRC/extmod/extmod.mk"; then
    sed -i '/shared\/libc\/printf.c/d' "$SRC/extmod/extmod.mk"
fi

cd "$SRC/ports/unix"
make -j6 VARIANT=minimal CROSS_COMPILE=x86_64-nyonos- \
    CFLAGS_EXTRA="--sysroot=$SYSROOT" \
    LDFLAGS_EXTRA="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib -lc"

"$TOOLCHAIN/bin/x86_64-nyonos-strip" build-minimal/micropython -o "$BIN"
echo "$BIN"
