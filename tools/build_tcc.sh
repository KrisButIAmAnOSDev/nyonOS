#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
SRC="$ROOT/build/ports/tcc"
UPSTREAM="${NYONOS_TCC_SRC:-/home/quan/kawkaw/tcc-bootstrap/tinycc-mob}"
BIN="$HERE/tcc.bin"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain16}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"

if [ ! -x "$TOOLCHAIN/bin/x86_64-nyonos-gcc" ]; then
    echo "tcc: no nyonOS toolchain at $TOOLCHAIN" >&2
    exit 1
fi

if [ ! -f "$UPSTREAM/tcc.c" ]; then
    echo "tcc: no source at $UPSTREAM" >&2
    exit 1
fi

if [ ! -f "$SRC/tcc.c" ]; then
    mkdir -p "$ROOT/build/ports"
    rm -rf "$SRC"
    cp -r "$UPSTREAM" "$SRC"
    sed -i 's/#define CONFIG_TCC_PREDEFS 1/#define CONFIG_TCC_PREDEFS 0/' "$SRC/config.h"
    sed -i '25a #include <sys/stat.h>' "$SRC/tcc.c"
    sed -i '/if (!s->just_deps)/a\            if (!ret \&\& s->output_type == TCC_OUTPUT_EXE)\n                chmod(s->outfile, 0755);' "$SRC/tcc.c"
fi

export PATH="$TOOLCHAIN/bin:$PATH"
cd "$SRC"
x86_64-nyonos-gcc --sysroot="$SYSROOT" -O2 \
    -DTCC_TARGET_X86_64 \
    -DCONFIG_TCC_CRTPREFIX='"/usr/lib"' \
    -DCONFIG_TCC_LIBPATHS='"{B}:/usr/lib:/lib"' \
    -DCONFIG_TCCDIR='"/usr/lib/tcc"' \
    -DCONFIG_TCC_SYSINCLUDEPATHS='"/usr/include"' \
    -DCONFIG_TCC_ELFINTERP='"/usr/lib/ld.so"' \
    -L"$SYSROOT/usr/local/lib" tcc.c -o "$BIN" \
    -ldl -lc \
    -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
x86_64-nyonos-strip "$BIN" -o "$BIN.stripped"
mv "$BIN.stripped" "$BIN"

echo "$BIN"
