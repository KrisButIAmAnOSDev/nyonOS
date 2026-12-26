#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/libxcrypt-4.5.1"
ARCHIVE="$ROOT/build/ports/libxcrypt.tar.xz"
BUILD="$ROOT/build/ports/libxcrypt-nyonhost/build"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure.ac" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "libxcrypt: downloading 4.5.1" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://deb.debian.org/debian/pool/main/libx/libxcrypt/libxcrypt_4.5.1.orig.tar.xz
    tar xf "$ARCHIVE" -C "$ROOT/build/ports"
fi

if [ ! -f "$SRC/configure" ]; then
    (cd "$SRC" && ./autogen.sh >/dev/null)
fi

python3 - "$SRC/build-aux/m4-autogen/config.sub" <<'PYEOF'
import sys

p = sys.argv[1]
s = open(p).read()
old = "\t| fiwix* \\\n"
if old in s and "nyonos" not in s:
    open(p, "w").write(s.replace(old, "\t| fiwix* | nyonos* \\\n", 1))
elif "nyonos" not in s:
    sys.exit("config.sub anchor missing: " + p)
PYEOF

mkdir -p "$BUILD"
cd "$BUILD"
if [ ! -f Makefile ]; then
    CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
    CPPFLAGS="-D_GNU_SOURCE --sysroot=$SYSROOT" \
    CFLAGS="-O2 -g0 -fPIE --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    timeout 600 "$SRC/configure" \
        --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
        --prefix=/usr/local --enable-hashes=strong >/dev/null
fi

timeout 1200 make -j6 >/dev/null
timeout 600 make install DESTDIR="$SYSROOT" >/dev/null
echo "built libxcrypt for nyonOS (installed to sysroot)"
