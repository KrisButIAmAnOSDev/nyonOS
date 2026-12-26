#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
PORTS="$ROOT/build/ports"
WORK="$PORTS/pkgbuild-work"
REPO="$PORTS/repo-live"
KEYDIR="$ROOT/build/xbps-repo"
HOSTXBPS="$PORTS/xbps-host-inst"
SYSROOT="$TC/sysroot"
SSLDIR="$PORTS/libressl-nyonhost/inst/usr/local"

if [ ! -x "$HOSTXBPS/bin/xbps-create" ] || [ ! -x "$HOSTXBPS/bin/xbps-rindex" ]; then
    bash "$ROOT/tools/build_xbps_host.sh" >/dev/null
fi

export LD_LIBRARY_PATH="$HOSTXBPS/lib"
CREATE="$HOSTXBPS/bin/xbps-create"
RINDEX="$HOSTXBPS/bin/xbps-rindex"

rm -rf "$WORK" "$REPO"
mkdir -p "$WORK" "$REPO"

stage_license() {
    # stage_license <pkgdir> <license-src> <name...>
    local dir="$1"
    shift
    local name="$(basename "$dir")"
    mkdir -p "$dir/usr/share/licenses/$name"
    local base
    for f in "$@"; do
        base="$(basename "$f")"
        if [ -f "$f" ]; then
            cp "$f" "$dir/usr/share/licenses/$name/$base"
        fi
    done
    return 0
}

make_pkg() {
    # make_pkg <pkgver> <short> <desc> <license> <srcdir> [depends...]
    local pkgver="$1" short="$2" desc="$3" lic="$4" srcdir="$5"
    shift 5
    local deps=""
    local d
    for d in "$@"; do
        [ -n "$deps" ] && deps="$deps "
        deps="$deps$d>=0"
    done
    local dep_arg=()
    if [ -n "$deps" ]; then
        dep_arg=(-D "$deps")
    fi
    (cd "$REPO" && "$CREATE" --compression gzip -A x86_64 \
        -n "$pkgver" -s "$short" --desc "$desc" \
        --homepage "https://github.com/KrisButIAmAnOSDev/nyonOS" \
        --license "$lic" \
        "${dep_arg[@]}" \
        "$srcdir")
}

copy_tree() {
    # copy_tree <src-tree> <dst>
    mkdir -p "$2"
    cp -a "$1"/. "$2"/ 2>/dev/null || cp -r "$1"/. "$2"/
}

# --- runit ---
D="$WORK/runit"; copy_tree "$ROOT/tools/runit-nyonhost" "$D"
stage_license "$D" "$PORTS/admin/runit-2.3.1/package/COPYING"
make_pkg runit-2.3.1_1 "runit init system" \
    "runit PID 1, runsv, runsvdir, sv, chpst" BSD-3 "$D"

# --- xbps (+libxbps) ---
D="$WORK/xbps"; copy_tree "$ROOT/tools/xbps-nyonhost" "$D"
stage_license "$D" "$PORTS/xbps-nyon/LICENSE" "$PORTS/xbps-nyon/LICENSE.3RDPARTY"
make_pkg xbps-0.60.7_1 "XBPS package manager" \
    "xbps-install/query/remove and libxbps" BSD-2 "$D" zlib

# --- gcc + binutils ---
D="$WORK/gcc"
copy_tree "$ROOT/tools/gcc-nyonhost" "$D"
stage_license "$D" "$TC/src/gcc-16.2.0/COPYING" "$TC/src/gcc-16.2.0/COPYING3" \
    "$TC/src/binutils-2.39/COPYING"
make_pkg gcc-16.2.0_1 "GCC C compiler for nyonOS" \
    "gcc driver, cc1, binutils" GPL-3.0-or-later "$D" zlib

# --- cpython ---
D="$WORK/cpython"
copy_tree "$ROOT/tools/cpython-nyonhost" "$D"
stage_license "$D" "$PORTS/Python-3.14.11/LICENSE"
make_pkg cpython-3.14.11_1 "CPython interpreter" \
    "python3 with _ssl against LibreSSL" PSF-2 "$D" zlib

# --- openssh ---
D="$WORK/openssh"
copy_tree "$ROOT/tools/openssh-nyonhost" "$D"
stage_license "$D" "$PORTS/openssh-10.6p2/LICENCE"
make_pkg openssh-10.6p2_1 "OpenSSH client and server" \
    "ssh, sshd, scp, sftp-server, ssh-keygen" BSD "$D" zlib

# --- links ---
D="$WORK/links"
copy_tree "$ROOT/tools/links-nyonhost" "$D"
stage_license "$D" "$PORTS/links-2.30/COPYING"
make_pkg links-2.30_1 "Links text web browser" \
    "links -dump and interactive text browser" GPL-2.0-or-later "$D" zlib

# --- libraries (runtime deps) ---
D="$WORK/zlib"
mkdir -p "$D/usr/lib" "$D/usr/local/include"
cp "$SYSROOT/usr/local/lib/libz.so" "$D/usr/lib/"
cp "$SYSROOT/usr/local/include/zlib.h" "$SYSROOT/usr/local/include/zconf.h" "$D/usr/local/include/" 2>/dev/null || true
stage_license "$D" "$SYSROOT/usr/local/include/zlib.h"
make_pkg zlib-1.3.1_1 "zlib compression library" \
    "gzip/zlib shared library" Zlib "$D"

D="$WORK/ncurses"
mkdir -p "$D/usr/lib"
cp -a "$PORTS"/ncroot/usr/lib/libncurses.so* "$D/usr/lib/"
cp -a "$PORTS"/ncroot/usr/lib/libncursesw.so* "$D/usr/lib/"
stage_license "$D" "$PORTS/ncurses-6.5/COPYING"
make_pkg ncurses-6.5_1 "ncurses terminal library" \
    "ncursesw/ncurses shared libraries" MIT "$D"

D="$WORK/libarchive"
mkdir -p "$D/usr/local/lib"
cp "$PORTS/libarchive-nyonhost/build/.libs/libarchive.a" "$D/usr/local/lib/"
stage_license "$D" "$PORTS/libarchive-3.8.10/COPYING"
make_pkg libarchive-3.8.10_1 "libarchive" \
    "archive reading/writing library" BSD-2 "$D" zlib libbz2 liblzma libzstd

D="$WORK/libbz2"
mkdir -p "$D/usr/local/lib" "$D/usr/local/include"
cp "$SYSROOT/usr/local/lib/libbz2.a" "$D/usr/local/lib/"
cp "$SYSROOT/usr/local/include/bzlib.h" "$D/usr/local/include/" 2>/dev/null || true
stage_license "$D" "$PORTS/bzip2-1.0.8/COPYING"
make_pkg libbz2-1.0.8_1 "bzip2 library" \
    "bzip2 shared objects" BSD-3 "$D"

D="$WORK/liblzma"
mkdir -p "$D/usr/local/lib"
cp "$SYSROOT/usr/local/lib/liblzma.a" "$D/usr/local/lib/"
stage_license "$D" "$PORTS/xz-5.8.5/COPYING"
make_pkg liblzma-5.8.5_1 "xz/lzma library" \
    "xz stream compression library" "public-domain" "$D"

D="$WORK/libzstd"
mkdir -p "$D/usr/local/lib" "$D/usr/local/include"
cp "$SYSROOT/usr/local/lib/libzstd.a" "$D/usr/local/lib/"
cp "$SYSROOT/usr/local/include/zstd.h" "$D/usr/local/include/" 2>/dev/null || true
stage_license "$D" "$PORTS/zstd-1.5.6/LICENSE"
make_pkg libzstd-1.5.6_1 "zstd library" \
    "zstandard compression library" BSD "$D"

D="$WORK/libssl"
mkdir -p "$D/usr/local/lib"
cp "$SSLDIR/lib/libssl.a" "$SSLDIR/lib/libcrypto.a" "$D/usr/local/lib/"
stage_license "$D" "$PORTS/libressl-4.4.1/COPYING"
make_pkg libssl-4.4.1_1 "LibreSSL TLS libraries" \
    "libssl and libcrypto (static)" ISC "$D"

# --- tinygl ---
D="$WORK/tinygl"
if [ ! -f "$ROOT/tools/tinygl-nyonhost/usr/local/lib/libTinyGL.a" ]; then
    bash "$ROOT/tools/build_tinygl.sh" >/dev/null
fi
mkdir -p "$D/usr/local/lib" "$D/usr/local/include/GL" \
         "$D/usr/local/include/tinygl"
cp "$ROOT/tools/tinygl-nyonhost/usr/local/lib/libTinyGL.a" "$D/usr/local/lib/"
cp "$ROOT/tools/tinygl-nyonhost/usr/local/include/GL/gl.h" "$D/usr/local/include/GL/"
cp "$ROOT/tools/tinygl-nyonhost/usr/local/include/tinygl/"*.h "$D/usr/local/include/tinygl/"
stage_license "$D" "$PORTS/TinyGL/LICENSE"
make_pkg tinygl-0.4.1_1 "TinyGL software OpenGL library" \
    "software subset of OpenGL 1.1 (static library and headers)" Zlib "$D"

# --- single-file binaries ---
single_pkg() {
    # single_pkg <name> <pkgver> <short> <desc> <license> <bin-path> <licenses...>
    local name="$1" pkgver="$2" short="$3" desc="$4" lic="$5" bin="$6"
    shift 6
    local d="$WORK/$name"
    mkdir -p "$d/usr/bin"
    cp "$bin" "$d/usr/bin/$name"
    chmod 755 "$d/usr/bin/$name"
    stage_license "$d" "$@"
    make_pkg "$pkgver" "$short" "$desc" "$lic" "$d" $SINGLE_DEPS
}

SINGLE_DEPS="ncurses"
[ -f "$ROOT/tools/nano.bin" ] && single_pkg nano nano-8.5_1 \
    "nano text editor" "small text editor" GPL-3.0-or-later \
    "$ROOT/tools/nano.bin" "$PORTS/nano-8.5/COPYING"
SINGLE_DEPS=

[ -f "$ROOT/tools/lua.bin" ] && single_pkg lua lua-5.4_1 \
    "Lua interpreter" "Lua 5.4 scripting language" MIT \
    "$ROOT/tools/lua.bin"

[ -f "$ROOT/tools/micropython.bin" ] && single_pkg micropython micropython-1.24.0_1 \
    "MicroPython" "small Python implementation" MIT \
    "$ROOT/tools/micropython.bin"

[ -f "$ROOT/tools/fastfetch.bin" ] && single_pkg fastfetch fastfetch-2.0_1 \
    "fastfetch system info" "fetch OS info in style" MIT \
    "$ROOT/tools/fastfetch.bin"

for db in dropbear dropbearkey dbclient dropbearconvert; do
    [ -f "$ROOT/tools/$db.bin" ] && single_pkg "$db" "$db-2024.85_1" \
        "Dropbear $db" "Dropbear SSH suite component" MIT \
        "$ROOT/tools/$db.bin"
done

[ -f "$ROOT/tools/gnumake.bin" ] && single_pkg gmake gmake-4.4.1_1 \
    "GNU Make" "make build tool" GPL-3.0-or-later \
    "$ROOT/tools/gnumake.bin" "$PORTS/make-4.4.1/COPYING"

[ -f "$ROOT/tools/tcc.bin" ] && single_pkg tcc tcc-0.9.27_1 \
    "Tiny C Compiler" "small C compiler" LGPL-2.0-or-later \
    "$ROOT/tools/tcc.bin" "$PORTS/tcc/COPYING"

# --- sign, index, convert repodata to gzip, regenerate seed key ---
KEY="$KEYDIR/repo-key.pem"
cd "$REPO"
for f in *.xbps; do
    "$RINDEX" --privkey "$KEY" --sign-pkg "$f" >/dev/null
done
"$RINDEX" --signedby "nyonOS test repo" --privkey "$KEY" -a ./*.xbps >/dev/null
"$RINDEX" --signedby "nyonOS test repo" --privkey "$KEY" -s . >/dev/null

python3 - <<'PYEOF'
import subprocess, gzip, tarfile, io, base64, hashlib, struct, re, os

repo = os.getcwd()
raw = subprocess.run(['zstd', '-d', '-c', 'x86_64-repodata'],
                     capture_output=True).stdout
open('x86_64-repodata', 'wb').write(gzip.compress(raw))
tf = tarfile.open(fileobj=io.BytesIO(raw))
meta = tf.extractfile("index-meta.plist").read().decode()
m = re.search(r"<key>public-key</key>\s*<data>(.*?)</data>", meta, re.S)
pub_b64 = "".join(m.group(1).split())
pem_text = base64.b64decode(pub_b64).decode()
der_b64 = "".join(l.strip() for l in pem_text.splitlines()
                  if l and not l.startswith("-----"))
der = base64.b64decode(der_b64)


def read_len(b, i):
    l = b[i]
    i += 1
    if l & 0x80:
        n = l & 0x7f
        l = int.from_bytes(b[i:i+n], "big")
        i += n
    return l, i


def read_tlv(b, i):
    tag = b[i]
    i += 1
    l, i = read_len(b, i)
    return tag, b[i:i+l], i+l


tag, spki, _ = read_tlv(der, 0)
tag, alg, j = read_tlv(spki, 0)
tag, bitstr, j = read_tlv(spki, j)
tag, seq, _ = read_tlv(bitstr[1:], 0)
tag, n_bytes, j = read_tlv(seq, 0)
tag, e_bytes, j = read_tlv(seq, j)


def mpint(x):
    if x[0] & 0x80:
        x = b"\x00" + x
    return struct.pack(">I", len(x)) + x


blob = struct.pack(">I", 7) + b"ssh-rsa" + mpint(e_bytes) + mpint(n_bytes)
md5 = hashlib.md5(blob).hexdigest()
fname = ":".join(md5[i:i+2] for i in range(0, len(md5), 2)) + ".plist"
lines = [pub_b64[i:i+68] for i in range(0, len(pub_b64), 68)]
plist = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple Computer//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>public-key</key>
\t<data>
""" + "\n".join("\t" + l for l in lines) + """
\t</data>
\t<key>public-key-size</key>
\t<integer>2048</integer>
\t<key>signature-by</key>
\t<string>nyonOS test repo</string>
</dict>
</plist>
"""
open("seed-key.plist", "w").write(plist)
open("keyfile-name.txt", "w").write(fname)
print("seed:", fname)
PYEOF

ls -lh "$REPO"
echo "repo ready: $REPO"
