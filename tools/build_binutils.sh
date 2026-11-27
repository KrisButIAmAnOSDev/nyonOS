#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRCROOT="${NYONOS_BINUTILS_SRC:-/home/quan/kawkaw/nyonos-toolchain/src/binutils-2.39}"
BUILD="$SRCROOT/build-native"
DEST="$ROOT/build/binutils-native"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"
LDFLAGS_NATIVE="-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib -L$SYSROOT/usr/local/lib"

if [ ! -f "$SRCROOT/configure" ]; then
    echo "binutils: source not found at $SRCROOT" >&2
    exit 1
fi

export PATH="$TOOLCHAIN/bin:$PATH"

if [ ! -f "$BUILD/Makefile" ] || \
   ! grep -qF -- "$LDFLAGS_NATIVE" "$BUILD/Makefile"; then
    echo "binutils: configuring native build" >&2
    rm -rf "$BUILD"
    mkdir -p "$BUILD"
    cd "$BUILD"
    LDFLAGS="$LDFLAGS_NATIVE" ../configure \
        --host=x86_64-nyonos \
        --target=x86_64-nyonos \
        --prefix=/usr \
        --with-sysroot="$SYSROOT" \
        --disable-werror \
        --disable-nls \
        --disable-gdb \
        --disable-sim \
        --disable-readline \
        CC=x86_64-nyonos-gcc \
        CXX=x86_64-nyonos-g++ \
        AR=x86_64-nyonos-ar > /dev/null
fi

if [ ! -f "$BUILD/gas/as-new" ]; then
    echo "binutils: building (this takes a while)" >&2
    cd "$BUILD"
    LDFLAGS="$LDFLAGS_NATIVE" make -j6 > /dev/null
fi

mkdir -p "$DEST"
strip_tool="$TOOLCHAIN/bin/x86_64-nyonos-strip"

for pair in \
    "gas/as-new:as" \
    "ld/ld-new:ld" \
    "binutils/objdump:objdump" \
    "binutils/readelf:readelf" \
    "binutils/nm-new:nm" \
    "binutils/ar:ar" \
    "binutils/strip-new:strip" \
    "binutils/objcopy:objcopy" \
    "binutils/size:size" \
    "binutils/strings:strings" \
    "binutils/ranlib:ranlib" \
    "binutils/addr2line:addr2line"; do
    src="${pair%%:*}"
    name="${pair##*:}"
    if [ -f "$BUILD/$src" ]; then
        cp "$BUILD/$src" "$DEST/$name"
        if [ -x "$strip_tool" ]; then
            "$strip_tool" "$DEST/$name" -o "$DEST/$name.stripped" 2>/dev/null || true
            if [ -f "$DEST/$name.stripped" ]; then
                mv "$DEST/$name.stripped" "$DEST/$name"
            fi
        fi
    fi
done

echo "$DEST"
