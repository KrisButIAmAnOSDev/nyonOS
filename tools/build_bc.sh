#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
ARCHIVE="$ROOT/build/ports/bc.tar.gz"
SRC="$ROOT/build/ports/bc-1.07.1"
BUILD="$SRC/build-nyon"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"
BIN="$ROOT/src/user/bin/bc"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "bc: downloading 1.07.1" >&2
    curl -fsSL -o "$ARCHIVE" https://ftp.gnu.org/gnu/bc/bc-1.07.1.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

export PATH="$TOOLCHAIN/bin:$PATH"

if [ ! -f "$BUILD/Makefile" ]; then
    mkdir -p "$BUILD"
    cd "$BUILD"
    ../configure --host=x86_64-nyonos --target=x86_64-nyonos --prefix=/usr \
        --without-readline --without-libedit CC=x86_64-nyonos-gcc \
        CFLAGS="-O2 -D__GNU_LIBRARY__ -Dgetenv=getenv" > /dev/null
fi

sed -i 's|am_libbc_a_OBJECTS = getopt.$(OBJEXT) getopt1.$(OBJEXT) \\|am_libbc_a_OBJECTS = \\|' "$BUILD/lib/Makefile"
sed -i '/vfprintf.$(OBJEXT) number.$(OBJEXT)/s/vfprintf.$(OBJEXT) //' "$BUILD/lib/Makefile"
rm -f "$BUILD/lib/getopt.o" "$BUILD/lib/getopt1.o" "$BUILD/lib/vfprintf.o"

if [ ! -f "$BUILD/bc/libmath.h" ] || ! grep -q '^{"' "$BUILD/bc/libmath.h"; then
    (cd "$BUILD/bc" && bc -c "$SRC/bc/libmath.b" </dev/null > libmath.h && \
        "$SRC/bc/fix-libmath_h" >/dev/null 2>&1)
fi

cd "$BUILD"
make -j6 LDFLAGS="-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib -L$SYSROOT/usr/local/lib" > /dev/null

mkdir -p "$(dirname "$BIN")"
cp bc/bc "$BIN"
"$TOOLCHAIN/bin/x86_64-nyonos-strip" "$BIN" -o "$BIN.stripped"
mv "$BIN.stripped" "$BIN"

echo "built $BIN"
