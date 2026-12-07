#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
ARCHIVE="$ROOT/build/ports/zlib.tar.gz"
SRC="$ROOT/build/ports/zlib-1.3.1"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -f "$SRC/zlib.h" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "zlib: downloading 1.3.1" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

export PATH="$TOOLCHAIN/bin:$PATH"
export PATH="$ROOT/../nyonos-toolchain/toolchain-all/bin:$PATH"

cd "$SRC"
x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 -fPIC -shared -nostartfiles -nodefaultlibs -I. \
    adler32.c compress.c crc32.c deflate.c gzclose.c gzlib.c gzread.c gzwrite.c \
    infback.c inffast.c inflate.c inftrees.c trees.c uncompr.c zutil.c \
    -o "$HERE/libz.so" -Wl,-soname,libz.so -Wl,--defsym,__dso_handle=0

cp zlib.h zconf.h "$SYSROOT/usr/local/include/"
"$ROOT/../nyonos-toolchain/toolchain16/bin/x86_64-nyonos-strip" "$HERE/libz.so" \
    -o "$HERE/libz.so.stripped"
mv "$HERE/libz.so.stripped" "$HERE/libz.so"
cp "$HERE/libz.so" "$SYSROOT/usr/local/lib/libz.so"

cd "$ROOT"
x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 -L"$SYSROOT/usr/local/lib" \
    src/user/ztest.c -o src/user/bin/ztest -lz \
    -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib

echo "built libz.so + ztest"
