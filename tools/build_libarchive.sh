#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/libarchive-3.8.10"
ARCHIVE="$ROOT/build/ports/libarchive.tar.gz"
BUILD="$ROOT/build/ports/libarchive-nyonhost/build"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "libarchive: downloading 3.8.10" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://www.libarchive.org/downloads/libarchive-3.8.10.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

python3 - "$SRC/build/autoconf/config.sub" <<'PYEOF'
import sys

p = sys.argv[1]
s = open(p).read()
old = "| fiwix* \\\n"
if old in s and "nyonos" not in s:
    open(p, "w").write(s.replace(old, "| fiwix* | nyonos* \\\n", 1))
elif "nyonos" not in s:
    sys.exit("config.sub anchor missing: " + p)
PYEOF

if [ ! -f "$SYSROOT/usr/local/lib/libarchive.a" ]; then
    mkdir -p "$BUILD"
    cd "$BUILD"
    if [ ! -f Makefile ]; then
        CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
        CPPFLAGS="-D_GNU_SOURCE --sysroot=$SYSROOT" \
        CFLAGS="-O2 -g0 -fPIC --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
        LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
        timeout 600 "$SRC/configure" \
            --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
            --prefix=/usr/local --disable-shared \
            --without-openssl --without-xml2 \
            --without-expat --disable-bsdtar --disable-bsdcat \
            --disable-bsdcpio --disable-bsdunzip >/dev/null
    fi
    timeout 2400 make -j6 >/dev/null
    timeout 600 make install DESTDIR="$SYSROOT" >/dev/null
fi
echo "built libarchive for nyonOS (installed to sysroot)"
