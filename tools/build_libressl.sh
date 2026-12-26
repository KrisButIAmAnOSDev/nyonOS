#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/libressl-4.4.1"
ARCHIVE="$ROOT/build/ports/libressl.tar.gz"
WORK="$ROOT/build/ports/libressl-nyonhost"
BUILD="$WORK/build"
INST="$WORK/inst"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "libressl: downloading 4.4.1" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://ftp.openbsd.org/pub/OpenBSD/LibreSSL/libressl-4.4.1.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

python3 - "$SRC" <<'PYEOF'
import sys

src = sys.argv[1]


def replace_once(rel, old, new):
    p = src + "/" + rel
    s = open(p).read()
    if new in s:
        return
    n = s.count(old)
    if n != 1:
        sys.exit("%s: anchor found %d times, expected 1" % (rel, n))
    open(p, "w").write(s.replace(old, new, 1))


replace_once("config.sub",
             "\t     | fiwix* | mlibc* )\n",
             "\t     | fiwix* | mlibc* | nyonos* )\n")
replace_once("crypto/compat/arc4random.h",
             "#elif defined(__linux__)\n#include \"arc4random_linux.h\"",
             "#elif defined(__linux__) || defined(__nyonos__)\n"
             "#include \"arc4random_linux.h\"")
PYEOF

mkdir -p "$BUILD"
cd "$BUILD"
if [ ! -f Makefile ]; then
    CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
    CPPFLAGS="-D_GNU_SOURCE --sysroot=$SYSROOT" \
    CFLAGS="-O2 -g0 -fPIC --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    timeout 600 "$SRC/configure" \
        --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
        --prefix=/usr/local --disable-shared >/dev/null
fi

timeout 2400 make -j6 >/dev/null
rm -rf "$INST"
timeout 600 make install DESTDIR="$INST" >/dev/null
echo "built LibreSSL for nyonOS (inst: $INST/usr/local)"
