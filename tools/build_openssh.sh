#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/openssh-10.6p2"
ARCHIVE="$ROOT/build/ports/openssh.tar.gz"
WORK="$ROOT/build/ports/openssh-nyonhost"
BUILD="$WORK/build"
INST="$WORK/inst"
STAGE="$ROOT/tools/openssh-nyonhost"
SSLDIR="$ROOT/build/ports/libressl-nyonhost/inst/usr/local"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "openssh: downloading 10.6p2" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-10.6p2.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

python3 - "$SRC/config.sub" <<'PYEOF'
import sys

p = sys.argv[1]
s = open(p).read()
old = "\t     | fiwix* | mlibc* )\n"
if old in s:
    open(p, "w").write(s.replace(old, "\t     | fiwix* | mlibc* | nyonos* )\n", 1))
elif "nyonos" not in s:
    sys.exit("config.sub anchor missing: " + p)
PYEOF

if [ ! -f "$SSLDIR/lib/libcrypto.a" ]; then
    bash "$HERE/build_libressl.sh" >/dev/null
fi
if [ ! -f "$SYSROOT/usr/local/lib/libcrypt.a" ]; then
    bash "$HERE/build_libxcrypt.sh" >/dev/null
fi

mkdir -p "$BUILD"
cd "$BUILD"
if [ ! -f Makefile ]; then
    CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
    CPPFLAGS="-D_GNU_SOURCE --sysroot=$SYSROOT" \
    CFLAGS="-O2 -g0 --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
    timeout 600 "$SRC/configure" \
        --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
        --prefix=/usr/local \
        --with-ssl-dir="$SSLDIR" \
        --with-zlib="$SYSROOT/usr/local" \
        --without-pam --with-sandbox=no --with-pie \
        --with-default-path=/usr/local/bin:/usr/local/sbin:/BIN:/usr/bin:/bin >/dev/null
fi

timeout 2400 make -j6 >/dev/null
rm -rf "$INST"
timeout 600 make install DESTDIR="$INST" >/dev/null

rm -rf "$STAGE"
mkdir -p "$STAGE/usr"
cp -r "$INST/usr/local" "$STAGE/usr/"
rm -rf "$STAGE/usr/local/share/man"
echo "built OpenSSH for nyonOS (stage: $STAGE/usr/local)"
