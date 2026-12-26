#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
PORTS="$ROOT/build/ports"
SRC="$PORTS/xbps-host-src"
PREFIX="$PORTS/xbps-host-inst"

if [ -x "$PREFIX/bin/xbps-create" ] && [ -x "$PREFIX/bin/xbps-rindex" ]; then
    exit 0
fi

if ! command -v pkg-config >/dev/null 2>&1 ||
   ! pkg-config --exists libarchive libssl; then
    echo "host build needs pkg-config with libarchive and libssl" >&2
    exit 1
fi

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$PORTS"
    git clone --depth 1 https://github.com/void-linux/xbps.git "$SRC"
fi

JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
if [ "$JOBS" -gt 6 ]; then
    JOBS=6
fi

cd "$SRC"
./configure --prefix="$PREFIX" >/dev/null
make -j"$JOBS" >/dev/null
make install >/dev/null 2>&1 || true

if [ ! -x "$PREFIX/bin/xbps-create" ] || [ ! -x "$PREFIX/bin/xbps-rindex" ]; then
    echo "host xbps build did not produce tools" >&2
    exit 1
fi
echo "built host XBPS tools (prefix: $PREFIX)"
