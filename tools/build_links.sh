#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/links-2.30"
ARCHIVE="$ROOT/build/ports/links.tar.gz"
WORK="$ROOT/build/ports/links-nyonhost"
BUILD="$WORK/build"
INST="$WORK/inst"
STAGE="$ROOT/tools/links-nyonhost"
SSLDIR="$ROOT/build/ports/libressl-nyonhost/inst/usr/local"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "links: downloading 2.30" >&2
    curl -fsSL -o "$ARCHIVE" https://links.twibright.com/download/links-2.30.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

# Links bundles an ancient config.sub that does not know nyonOS (or
# even x86_64); reuse the nyonos-patched one from the CPython tree.
PYCS="$ROOT/build/ports/Python-3.14.11/config.sub"
if [ -f "$PYCS" ]; then
    cp "$PYCS" "$SRC/config.sub"
else
    python3 - "$SRC/config.sub" <<'PYEOF'
import sys

p = sys.argv[1]
s = open(p).read()
old = "| fiwix*"
if old in s and "nyonos" not in s:
    s = s.replace(old, "| fiwix* | nyonos*", 1)
    open(p, "w").write(s)
elif "nyonos" not in s:
    sys.exit("config.sub anchor missing and no CPython config.sub: " + p)
PYEOF
fi
chmod +x "$SRC/config.sub"

if [ ! -f "$SSLDIR/lib/libssl.a" ]; then
    bash "$ROOT/tools/build_libressl.sh" >/dev/null
fi

mkdir -p "$BUILD"
cd "$BUILD"
CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
CPPFLAGS="-D_GNU_SOURCE --sysroot=$SYSROOT -I$SSLDIR/include" \
CFLAGS="-O2 -g0 -fPIE --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
LDFLAGS="-L$SSLDIR/lib -L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
timeout 600 "$SRC/configure" \
    --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
    --prefix=/usr/local \
    --disable-graphics --without-gpm \
    --with-ssl="$SSLDIR" --disable-ssl-pkgconfig >/dev/null

timeout 1200 make -j6 >/dev/null
rm -rf "$INST"
timeout 300 make install DESTDIR="$INST" >/dev/null

rm -rf "$STAGE"
mkdir -p "$STAGE/usr"
cp -r "$INST/usr/local" "$STAGE/usr/"
"$TC/toolchain16/bin/x86_64-nyonos-strip" "$STAGE/usr/local/bin/links"
echo "built Links for nyonOS (stage: $STAGE/usr/local)"
