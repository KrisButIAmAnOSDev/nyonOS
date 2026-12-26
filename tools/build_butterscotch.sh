#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
REPO="$ROOT/build/ports/Butterscotch"
SRC="$ROOT/build/ports/butterscotch-sdl"
STAGE="$HERE/butterscotch-nyonhost/usr/local"
BIN="$STAGE/bin/butterscotch"
PATCH="$HERE/butterscotch-nyonos.patch"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -x "$TOOLCHAIN/bin/x86_64-nyonos-gcc" ]; then
    echo "butterscotch: no nyonOS toolchain at $TOOLCHAIN" >&2
    exit 1
fi

if [ -x "$BIN" ] && [ ! "$PATCH" -nt "$BIN" ] && [ ! "$HERE/build_butterscotch.sh" -nt "$BIN" ]; then
    exit 0
fi

if [ ! -d "$REPO/.git" ]; then
    mkdir -p "$ROOT/build/ports"
    git clone --depth 1 https://github.com/ButterscotchRunner/Butterscotch "$REPO" >/dev/null 2>&1
fi
if ! git -C "$REPO" rev-parse --verify --quiet pr531 >/dev/null; then
    git -C "$REPO" fetch --depth 1 origin refs/pull/531/head:pr531 >/dev/null 2>&1
fi

rm -rf "$SRC"
mkdir -p "$SRC"
(cd "$REPO" && git archive pr531) | tar -x -C "$SRC"
(cd "$SRC" && patch -p1 < "$PATCH" >/dev/null)

export PATH="$TOOLCHAIN/bin:$PATH"
cd "$SRC"
mkdir -p compat/tmp
CC_STR="x86_64-nyonos-gcc --sysroot=$SYSROOT"
printf '%s' "$CC_STR" > compat/tmp/cc
cat > compat/config.mk <<'EOF'
OUTPUT_OBJ := -o$(space)
OUTPUT_EXE := -o$(space)
OBJ_EXT := o
CFLAGS := -O2 -DNDEBUG
INC := -I
DEFINE := -D
COMPILE_OBJ := -c
SYNTAX := gcc
EOF
printf '_CC := %s\nLIBS += -lrt\nLIBS += -ldl\n' "$CC_STR" >> compat/config.mk
make -j6 CC="$CC_STR" \
    BACKEND=sdl2 AUDIO_BACKEND=none IMAGE_DECODER=stb VIDEO_BACKEND=none \
    DISABLE_PHYSICS=1 DISABLE_LEGACY_GL=1 DISABLE_MODERN_GL=1 \
    SDL2_CFLAGS= SDL2_LIBS="-L$SYSROOT/usr/local/lib -lSDL2" \
    EXTRALIBS="-L$SYSROOT/usr/local/lib -lSDL2 -lm" \
    LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    >/dev/null

rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/share/licenses/butterscotch"
cp build/butterscotch "$BIN"
x86_64-nyonos-strip "$BIN" -o "$BIN.stripped"
mv "$BIN.stripped" "$BIN"
cp LICENSE "$STAGE/share/licenses/butterscotch/"
echo "built butterscotch (SDL renderer, PR #531)"
