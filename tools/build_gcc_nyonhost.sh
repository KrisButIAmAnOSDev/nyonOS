#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
export TC
SYSROOT="$TC/sysroot"
WORK="$ROOT/build/ports/gcc-nyonhost"
DEPS="$WORK/deps"
GCCSRC="$TC/src/gcc-16.2.0"
BINUTILS_SRC="$TC/src/binutils-2.39"
STAGE_TOOLS="$ROOT/tools/gcc-nyonhost"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

mkdir -p "$WORK/src" "$DEPS"

patch_config_sub() {
    python3 - "$1" <<'PYEOF'
import sys
p = sys.argv[1]
s = open(p).read()
if 'nyonos' in s:
    raise SystemExit(0)
for old, new in [
    ('\t     | fiwix* )\n', '\t     | fiwix* | nyonos* )\n'),
    ('\t     | fiwix* | mlibc* )\n', '\t     | fiwix* | mlibc* | nyonos* )\n'),
    ('| nsk* | powerunix* | genode* | zvmoe* | qnx* | emx* | zephyr*)',
     '| nsk* | powerunix* | genode* | zvmoe* | qnx* | emx* | zephyr* | nyonos*)'),
]:
    if old in s:
        open(p, 'w').write(s.replace(old, new, 1))
        raise SystemExit(0)
raise SystemExit('config.sub anchor missing: ' + p)
PYEOF
}

if [ ! -d "$WORK/src/gmp-6.3.0" ]; then
    cd "$WORK/src"
    curl -fsSL -o gmp.tar.xz https://ftp.gnu.org/gnu/gmp/gmp-6.3.0.tar.xz
    curl -fsSL -o mpfr.tar.gz https://ftp.gnu.org/gnu/mpfr/mpfr-4.2.2.tar.gz
    curl -fsSL -o mpc.tar.gz https://ftp.gnu.org/gnu/mpc/mpc-1.3.1.tar.gz
    tar xf gmp.tar.xz && tar xf mpfr.tar.gz && tar xf mpc.tar.gz
fi
patch_config_sub "$WORK/src/gmp-6.3.0/configfsf.sub" || true
patch_config_sub "$WORK/src/mpfr-4.2.2/config.sub" || true
patch_config_sub "$WORK/src/mpc-1.3.1/build-aux/config.sub" || true

CC16="$TC/ccache-bin/x86_64-nyonos-gcc"
DYNLINK="-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib"

build_dep() {
    name=$1; shift
    bdir="$WORK/build-$name"
    mkdir -p "$bdir"
    cd "$bdir"
    if [ ! -f Makefile ]; then
        PATH="$TC/toolchain16/bin:$PATH" CC="$CC16" CFLAGS="-O2 -g0 -std=gnu99" \
        LDFLAGS="$DYNLINK -L$DEPS/lib -L$SYSROOT/usr/local/lib" \
        "$WORK/src/$name/configure" --host=x86_64-nyonos --build=x86_64-pc-linux-gnu \
            --prefix="$DEPS" --disable-shared "$@" >/dev/null
    fi
    timeout 600 make -j6 >/dev/null
    PATH="$TC/toolchain16/bin:$PATH" timeout 300 make install >/dev/null
}

if [ ! -f "$DEPS/lib/libgmp.a" ]; then
    build_dep gmp-6.3.0 --disable-cxx
fi
if [ ! -f "$DEPS/lib/libmpfr.a" ]; then
    build_dep mpfr-4.2.2 --with-gmp="$DEPS"
fi
if [ ! -f "$DEPS/lib/libmpc.a" ]; then
    build_dep mpc-1.3.1 --with-gmp="$DEPS" --with-mpfr="$DEPS"
fi

if [ ! -f "$WORK/binutils-inst/usr/local/bin/as" ]; then
    mkdir -p "$WORK/build-binutils"
    cd "$WORK/build-binutils"
    if [ ! -f Makefile ]; then
        PATH="$TC/toolchain16/bin:$PATH" CC="$CC16" \
        CFLAGS="-O2 -g0 -std=gnu99 -I$SYSROOT/usr/local/include" \
        LDFLAGS="$DYNLINK -L$SYSROOT/usr/local/lib" \
        "$BINUTILS_SRC/configure" --build=x86_64-pc-linux-gnu \
            --host=x86_64-nyonos --target=x86_64-nyonos --prefix=/usr/local \
            --with-sysroot=/ --disable-werror --disable-nls --disable-gdb \
            --disable-sim --disable-gold --disable-gprofng \
            --enable-64-bit-bfd --with-system-zlib >/dev/null
    fi
    timeout 1200 make -j6 >/dev/null
    PATH="$TC/toolchain16/bin:$PATH" timeout 300 make install DESTDIR="$WORK/binutils-inst" >/dev/null
fi

if [ ! -f "$GCCSRC/gcc/config/nyonos.h" ]; then
    python3 "$TC/patch-gcc16.py" "$GCCSRC"
fi

GCC_LDFLAGS="-L$SYSROOT/usr/local/lib -static-libstdc++ -static-libgcc $DYNLINK"
mkdir -p "$WORK/build-gcc"
cd "$WORK/build-gcc"
if [ ! -f Makefile ]; then
    PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH" \
    CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc" \
    CXX="ccache $TC/toolchain-all/bin/x86_64-nyonos-g++" \
    CC_FOR_BUILD="ccache gcc" CXX_FOR_BUILD="ccache g++" \
    CFLAGS="-O2 -g0" CXXFLAGS="-O2 -g0" \
    CFLAGS_FOR_BUILD="-O2 -g0" CXXFLAGS_FOR_BUILD="-O2 -g0" \
    MAKEINFO=missing \
    "$GCCSRC/configure" --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
        --target=x86_64-nyonos --prefix=/usr/local --with-sysroot=/ \
        --with-build-sysroot="$SYSROOT" --with-gmp="$DEPS" \
        --with-mpfr="$DEPS" --with-mpc="$DEPS" --enable-languages=c \
        --disable-bootstrap --disable-multilib --disable-nls \
        --disable-werror --disable-libstdcxx --disable-libgomp \
        --disable-libatomic --disable-libitm --disable-libsanitizer \
        --disable-libvtv --disable-libffi --disable-libquadmath \
        --disable-libssp --disable-gprofng --disable-gcov \
        --enable-checking=none >/dev/null
fi
timeout 2400 make -j6 all-gcc LDFLAGS="$GCC_LDFLAGS" >/dev/null
timeout 900 make -j6 all-target-libgcc >/dev/null
rm -rf "$WORK/gcc-inst"
timeout 600 make -j6 install-gcc install-target-libgcc DESTDIR="$WORK/gcc-inst" >/dev/null

rm -rf "$STAGE_TOOLS"
mkdir -p "$STAGE_TOOLS/usr"
cp -r "$WORK/gcc-inst/usr/local" "$STAGE_TOOLS/usr/"
cp -r "$WORK/binutils-inst/usr/local/." "$STAGE_TOOLS/usr/local/"
cd "$STAGE_TOOLS/usr/local"
rm -rf share/man share/info \
    libexec/gcc/x86_64-nyonos/16.2.0/install-tools \
    libexec/gcc/x86_64-nyonos/16.2.0/plugin \
    libexec/gcc/x86_64-nyonos/16.2.0/lto1 \
    libexec/gcc/x86_64-nyonos/16.2.0/lto-wrapper \
    bin/lto-dump
find bin libexec x86_64-nyonos/bin -type f -exec sh -c \
    'head -c4 "$1" | grep -q "$(printf "\177ELF")" && "$TC/toolchain16/bin/x86_64-nyonos-strip" "$1"' _ {} \; 2>/dev/null || true
echo "built GCC for nyonOS (stage: $STAGE_TOOLS/usr/local)"
