#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/build/ports/make-4.4.1"
BIN="$HERE/gnumake.bin"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"
LDFLAGS_NATIVE="-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib -L$SYSROOT/usr/local/lib"

if [ ! -x "$TOOLCHAIN/bin/x86_64-nyonos-gcc" ]; then
    echo "gnumake: no nyonOS toolchain at $TOOLCHAIN" >&2
    exit 1
fi

export PATH="$TOOLCHAIN/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    rm -rf "$SRC"
    echo "gnumake: downloading make 4.4.1" >&2
    curl -fsSL -o "$ROOT/build/ports/make-4.4.1.tar.gz" \
        https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz
    tar xzf "$ROOT/build/ports/make-4.4.1.tar.gz" -C "$ROOT/build/ports"
    mv "$ROOT/build/ports/make-4.4.1" "$SRC" 2>/dev/null || true
    cp /home/quan/kawkaw/nyonos-toolchain/src/binutils-2.39/config.sub "$SRC/build-aux/config.sub"
    cp /home/quan/kawkaw/nyonos-toolchain/src/binutils-2.39/config.guess "$SRC/build-aux/config.guess"
fi

BUILD="$SRC/build-nyon"
if [ ! -f "$BUILD/Makefile" ]; then
    mkdir -p "$BUILD"
    cd "$BUILD"
    LDFLAGS="$LDFLAGS_NATIVE" ../configure \
        --host=x86_64-nyonos --target=x86_64-nyonos --prefix=/usr --disable-nls \
        CC=x86_64-nyonos-gcc AR=x86_64-nyonos-ar \
        CFLAGS="-O2 -Dgetenv=getenv -D__GNU_LIBRARY__" > /dev/null
    sed -i 's|src/getopt.$(OBJEXT) src/getopt1.$(OBJEXT) ||' Makefile
fi

if [ ! -f "$BUILD/make" ]; then
    cd "$BUILD"
    LDFLAGS="$LDFLAGS_NATIVE" make -j6 > /dev/null
fi

export PATH="$TOOLCHAIN/bin:$PATH"
"$TOOLCHAIN/bin/x86_64-nyonos-strip" "$BUILD/make" -o "$BIN"
echo "$BIN"
