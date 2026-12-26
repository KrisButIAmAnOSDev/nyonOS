#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/build/ports/TinyGL"
ARCHIVE="$ROOT/build/ports/TinyGL-0.4.1.tar.gz"
OBJ="$ROOT/build/ports/tinygl-obj"
STAGE="$HERE/tinygl-nyonhost/usr/local"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -x "$TOOLCHAIN/bin/x86_64-nyonos-gcc" ]; then
    echo "tinygl: no nyonOS toolchain at $TOOLCHAIN" >&2
    exit 1
fi

if [ ! -f "$SRC/src/zbuffer.c" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "tinygl: downloading 0.4.1" >&2
    curl -fsSL -o "$ARCHIVE" https://bellard.org/TinyGL/TinyGL-0.4.1.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

export PATH="$TOOLCHAIN/bin:$PATH"

CORE="api arrays clear clip error get image_util init light list matrix \
      memory misc msghandling select specbuf texture vertex zbuffer \
      zdither zline zmath ztriangle"

rm -rf "$OBJ"
mkdir -p "$OBJ"
for f in $CORE; do
    x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 -w \
        -I"$SRC/include" -I"$SRC/src" \
        -c "$SRC/src/$f.c" -o "$OBJ/$f.o"
done
ar rcs "$OBJ/libTinyGL.a" "$OBJ"/*.o

rm -rf "$STAGE"
mkdir -p "$STAGE/lib" "$STAGE/include/GL" "$STAGE/include/tinygl" \
         "$STAGE/share/licenses/tinygl"
cp "$OBJ/libTinyGL.a" "$STAGE/lib/"
cp "$SRC/include/GL/gl.h" "$STAGE/include/GL/"
cp "$SRC/src/zbuffer.h" "$SRC/src/zfeatures.h" "$STAGE/include/tinygl/"
cp "$SRC/LICENSE" "$STAGE/share/licenses/tinygl/"

cp "$OBJ/libTinyGL.a" "$SYSROOT/usr/local/lib/"
rm -rf "$SYSROOT/usr/local/include/GL" "$SYSROOT/usr/local/include/tinygl"
mkdir -p "$SYSROOT/usr/local/include/GL" "$SYSROOT/usr/local/include/tinygl"
cp "$SRC/include/GL/gl.h" "$SYSROOT/usr/local/include/GL/"
cp "$SRC/src/zbuffer.h" "$SRC/src/zfeatures.h" "$SYSROOT/usr/local/include/tinygl/"

build_app() {
    local src="$1" out="$2"
    x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 -Wall -Wextra \
        -I"$STAGE/include" -I"$SRC/include" \
        "$ROOT/src/user/$src" -o "$ROOT/src/user/bin/$out" \
        -L"$STAGE/lib" -L"$SYSROOT/usr/local/lib" -lTinyGL -lm -lc \
        -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
    x86_64-nyonos-strip "$ROOT/src/user/bin/$out" -o "$ROOT/src/user/bin/$out.stripped"
    mv "$ROOT/src/user/bin/$out.stripped" "$ROOT/src/user/bin/$out"
}

mkdir -p "$ROOT/src/user/bin"
build_app tinygltest.c tinygltest
build_app tinygldemo.c tinygldemo

echo "built libTinyGL.a + tinygltest + tinygldemo"
