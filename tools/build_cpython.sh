#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
WORK="$ROOT/build/ports/python-nyonhost"
SRC="$ROOT/build/ports/Python-3.14.11"
ARCHIVE="$ROOT/build/ports/python314.tar.xz"
BUILD="$WORK/build-python"
INST="$WORK/python-inst"
STAGE="$ROOT/tools/cpython-nyonhost"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "cpython: downloading 3.14.11" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://www.python.org/ftp/python/3.14.11/Python-3.14.11.tar.xz
    tar xf "$ARCHIVE" -C "$ROOT/build/ports"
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
             "\t     | fiwix* | mlibc* | cos* | mbr* | ironclad* )\n",
             "\t     | fiwix* | mlibc* | cos* | mbr* | ironclad* | nyonos* )\n")

for rel in ("configure.ac", "configure"):
    replace_once(rel,
                 "\t*-*-linux*)\n\t\tac_sys_system=Linux\n",
                 "\t*-*-linux* | *-*-nyonos*)\n\t\tac_sys_system=Linux\n")
    replace_once(rel,
                 "\t*-*-linux*)\n\t\tcase \"$host_cpu\" in\n",
                 "\t*-*-linux* | *-*-nyonos*)\n\t\tcase \"$host_cpu\" in\n")

replace_once("Python/fileutils.c",
             "#  elif defined(__ANDROID__) && defined(_GNU_SOURCE)\n"
             "#    define Py_STRERROR_R_GNU\n#  endif\n",
             "#  elif defined(__ANDROID__) && defined(_GNU_SOURCE)\n"
             "#    define Py_STRERROR_R_GNU\n"
             "#  elif defined(__nyonos__) && defined(_GNU_SOURCE)\n"
             "#    define Py_STRERROR_R_GNU\n#  endif\n")
PYEOF

SSLDIR="$ROOT/build/ports/libressl-nyonhost/inst/usr/local"
if [ ! -f "$SSLDIR/lib/libssl.a" ]; then
    bash "$ROOT/tools/build_libressl.sh" >/dev/null
fi

mkdir -p "$BUILD"
cd "$BUILD"
CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
CXX="ccache $TC/toolchain-all/bin/x86_64-nyonos-g++" \
CC_FOR_BUILD="ccache gcc" \
CXX_FOR_BUILD="ccache g++" \
CFLAGS="-O2 -g0 --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
CXXFLAGS="-O2 -g0 --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
LDFLAGS="-L$SSLDIR/lib -L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
CPPFLAGS="--sysroot=$SYSROOT -I$SSLDIR/include" \
timeout 600 "$SRC/configure" \
    --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
    --target=x86_64-nyonos --prefix=/usr/local \
    --with-build-python="$(command -v python3)" \
    --with-openssl="$SSLDIR" \
    --with-pkg-config=no --disable-shared --without-mimalloc \
    --without-readline --with-ensurepip=no \
    --disable-test-modules --disable-ipv6 \
    ac_cv_file__dev_ptmx=yes ac_cv_file__dev_ptc=no >/dev/null

timeout 2400 make -j6 >/dev/null
rm -rf "$INST"
timeout 600 make install DESTDIR="$INST" >/dev/null

rm -rf "$STAGE"
mkdir -p "$STAGE/usr"
cp -r "$INST/usr/local" "$STAGE/usr/"
mkdir -p "$STAGE/usr/local/etc/ssl/certs"
if [ -f /etc/ssl/certs/ca-certificates.crt ]; then
    cp /etc/ssl/certs/ca-certificates.crt "$STAGE/usr/local/etc/ssl/cert.pem"
    cp /etc/ssl/certs/ca-certificates.crt "$STAGE/usr/local/etc/ssl/certs/ca-certificates.crt"
fi
cd "$STAGE/usr/local"
rm -rf lib/python3.14/idlelib bin/idle3 bin/idle3.14
for f in bin/* lib/python3.14/lib-dynload/*.so; do
    [ -f "$f" ] || continue
    magic=$(head -c4 "$f" | od -An -tx1 | tr -d ' \n')
    if [ "$magic" = "7f454c46" ]; then
        "$TC/toolchain16/bin/x86_64-nyonos-strip" "$f"
    fi
done
echo "built CPython for nyonOS (stage: $STAGE/usr/local)"
