#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
PORTS="$ROOT/build/ports"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"
CC="ccache $TC/toolchain-all/bin/x86_64-nyonos-gcc"

build_bzip2() {
    local src="$PORTS/bzip2-1.0.8"
    if [ ! -f "$src/bzlib.c" ]; then
        mkdir -p "$PORTS"
        curl -fsSL -o "$PORTS/bzip2.tar.gz" \
            https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
        tar xzf "$PORTS/bzip2.tar.gz" -C "$PORTS"
    fi
    local out="$SYSROOT/usr/local/lib/libbz2.a"
    if [ ! -f "$out" ]; then
        local tmp="$PORTS/bzip2-nyonhost"
        mkdir -p "$tmp"
        cd "$tmp"
        for f in blocksort huffman crctable randtable compress decompress bzlib; do
            $CC --sysroot="$SYSROOT" -O2 -g0 -fPIC -D_GNU_SOURCE \
                -I"$src" -c "$src/$f.c" -o "$f.o"
        done
        $TC/toolchain16/bin/x86_64-nyonos-ar rcs "$out" *.o
        cp "$src/bzlib.h" "$SYSROOT/usr/local/include/"
    fi
}

build_xz() {
    local src="$PORTS/xz-5.8.5"
    if [ ! -f "$src/configure" ]; then
        mkdir -p "$PORTS"
        curl -fsSL -o "$PORTS/xz.tar.gz" \
            https://github.com/tukaani-project/xz/releases/download/v5.8.5/xz-5.8.5.tar.gz
        tar xzf "$PORTS/xz.tar.gz" -C "$PORTS"
    fi
    python3 - "$src/build-aux/config.sub" <<'PYEOF'
import sys

p = sys.argv[1]
s = open(p).read()
old = "| fiwix*"
if old in s and "nyonos" not in s:
    open(p, "w").write(s.replace(old, "| fiwix* | nyonos*", 1))
elif "nyonos" not in s:
    sys.exit("config.sub anchor missing: " + p)
PYEOF
    local out="$SYSROOT/usr/local/lib/liblzma.a"
    if [ ! -f "$out" ]; then
        local bdir="$PORTS/xz-nyonhost/build"
        mkdir -p "$bdir"
        cd "$bdir"
        if [ ! -f Makefile ]; then
            CC="$CC" \
            CPPFLAGS="-D_GNU_SOURCE --sysroot=$SYSROOT" \
            CFLAGS="-O2 -g0 -fPIC --sysroot=$SYSROOT -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
            LDFLAGS="-L$SYSROOT/usr/local/lib -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
            timeout 600 "$src/configure" \
                --build=x86_64-pc-linux-gnu --host=x86_64-nyonos \
                --prefix=/usr/local --disable-shared \
                --disable-xz --disable-xzdec --disable-lzmadec \
                --disable-lzmainfo --disable-scripts >/dev/null
        fi
        timeout 1200 make -j6 >/dev/null
        timeout 300 make install DESTDIR="$SYSROOT" >/dev/null
    fi
}

build_zstd() {
    local src="$PORTS/zstd-1.5.6"
    if [ ! -f "$src/lib/compress/zstd_compress.c" ]; then
        mkdir -p "$PORTS"
        curl -fsSL -o "$PORTS/zstd.tar.gz" \
            https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz
        tar xzf "$PORTS/zstd.tar.gz" -C "$PORTS"
    fi
    local out="$SYSROOT/usr/local/lib/libzstd.a"
    if [ ! -f "$out" ]; then
        local tmp="$PORTS/zstd-nyonhost"
        mkdir -p "$tmp"
        cd "$tmp"
        local objs=""
        for f in "$src"/lib/common/*.c "$src"/lib/compress/*.c "$src"/lib/decompress/*.c; do
            local o="$(basename "$f" .c).o"
            $CC --sysroot="$SYSROOT" -O2 -g0 -fPIC -D_GNU_SOURCE \
                -I"$src/lib" -I"$src/lib/common" -c "$f" -o "$o"
            objs="$objs $o"
        done
        $TC/toolchain16/bin/x86_64-nyonos-ar rcs "$out" $objs
        cp "$src/lib/zstd.h" "$SYSROOT/usr/local/include/"
        cp "$src/lib/decompress/zstd_decompress_block.h" "$SYSROOT/usr/local/include/" 2>/dev/null || true
        cp "$src/lib/zstd_errors.h" "$SYSROOT/usr/local/include/" 2>/dev/null || true
        cp "$src/lib/zdict.h" "$SYSROOT/usr/local/include/" 2>/dev/null || true
    fi
}

build_bzip2
build_xz
build_zstd
echo "built compression libs for nyonOS (sysroot/usr/local)"
