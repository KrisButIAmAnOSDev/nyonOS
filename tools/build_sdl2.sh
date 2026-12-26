#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
ARCHIVE="$ROOT/build/ports/SDL2.tar.gz"
SRC="$ROOT/build/ports/SDL2-2.32.8"
BUILD="$SRC/build-nyon"
PATCH="$HERE/sdl2-nyonos.patch"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"
BINUTILS_SRC="${NYONOS_BINUTILS_SRC:-$ROOT/../nyonos-toolchain/src/binutils-2.39}"

if [ ! -f "$PATCH" ]; then
    echo "sdl2: missing patch $PATCH" >&2
    exit 1
fi

if [ ! -f "$SRC/configure.ac" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "sdl2: downloading 2.32.8" >&2
    curl -fsSL -o "$ARCHIVE" https://www.libsdl.org/release/SDL2-2.32.8.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

if [ ! -f "$SRC/src/video/nyonos/SDL_nyonosvideo.c" ]; then
    echo "sdl2: applying nyonOS patch" >&2
    (cd "$SRC" && patch -p1 < "$PATCH")
fi

cp "$BINUTILS_SRC/config.sub" "$SRC/build-scripts/config.sub"
cp "$BINUTILS_SRC/config.guess" "$SRC/build-scripts/config.guess"

export PATH="$ROOT/../nyonos-toolchain/toolchain-all/bin:$TOOLCHAIN/bin:$PATH"

if [ ! -f "$BUILD/Makefile" ]; then
    mkdir -p "$BUILD"
    cd "$BUILD"
    ../configure --host=x86_64-nyonos --target=x86_64-nyonos --prefix=/usr \
        --with-sysroot="$SYSROOT" --enable-shared --disable-static \
        --disable-alsa --disable-pulseaudio --disable-esd --disable-arts \
        --disable-nas --disable-dbus --disable-udev --disable-video-x11 \
        --disable-video-wayland --disable-video-kmsdrm --disable-video-offscreen \
        --disable-video-opengl --disable-video-opengles --disable-video-rpi \
        --disable-vulkan --disable-ibus --disable-fcitx --disable-ime \
        --disable-jack --disable-pipewire --disable-sndio --disable-oss \
        --disable-joystick --disable-haptic --disable-sensor --disable-power \
        --disable-loadso --disable-iconv --enable-video-dummy \
        CC=x86_64-nyonos-gcc CFLAGS='-O2 -D__GNU_LIBRARY__' \
        LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" > /dev/null
fi

cd "$BUILD"
make -j6 > /dev/null

LIB="$BUILD/build/.libs/libSDL2-2.0.so.0.3200.8"
cp "$LIB" "$HERE/libSDL2.so"
cp "$LIB" "$SYSROOT/usr/local/lib/libSDL2.so"
cp -r "$SRC/include/SDL".h "$SYSROOT/usr/local/include/"
cp "$BUILD/include/SDL_config.h" "$SYSROOT/usr/local/include/SDL_config.h"
mkdir -p "$SYSROOT/usr/local/include/SDL2"
cp -r "$SRC/include/SDL".h "$SYSROOT/usr/local/include/SDL2/"
cp "$BUILD/include/SDL_config.h" "$SYSROOT/usr/local/include/SDL2/SDL_config.h"

echo "built $HERE/libSDL2.so"
