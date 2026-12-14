#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
ARCHIVE="$ROOT/build/ports/dropbear.tar.bz2"
SRC="$ROOT/build/ports/dropbear-2024.85"
TOOLCHAIN="${NYONOS_TOOLCHAIN:-$ROOT/../nyonos-toolchain/toolchain-all}"
SYSROOT="${NYONOS_SYSROOT:-$ROOT/../nyonos-toolchain/sysroot}"
CC="$TOOLCHAIN/bin/x86_64-nyonos-gcc"
STRIP="$ROOT/../nyonos-toolchain/toolchain16/bin/x86_64-nyonos-strip"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "dropbear: downloading 2024.85" >&2
    curl -fsSL -o "$ARCHIVE" \
        https://matt.ucc.asn.au/dropbear/releases/dropbear-2024.85.tar.bz2
    tar xjf "$ARCHIVE" -C "$ROOT/build/ports"
fi

cat > "$SRC/localoptions.h" <<'EOF'
#ifndef DROPBEAR_LOCALOPTIONS_H
#define DROPBEAR_LOCALOPTIONS_H

#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_CLIENT_PASSWORD_AUTH 1

#endif
EOF

export PATH="$TOOLCHAIN/bin:$PATH"
cd "$SRC"
make clean >/dev/null 2>&1 || true
CC="$CC" \
CFLAGS="--sysroot=$SYSROOT -fPIE -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib" \
LDFLAGS="-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib -L$SYSROOT/usr/local/lib" \
./configure --host=x86_64-linux-gnu --disable-zlib --disable-utmp \
    --disable-utmpx --disable-lastlog >/dev/null
make -j6 >/dev/null

for b in dropbear dropbearkey dbclient dropbearconvert; do
    "$STRIP" -o "$HERE/$b.bin" "$SRC/$b"
done
echo "built dropbear binaries"
