#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/xbps-nyon"
WORK="$ROOT/build/ports/xbps-nyonhost"
BUILD="$WORK/build"
INST="$WORK/inst"
STAGE="$ROOT/tools/xbps-nyonhost"
SSLDIR="$ROOT/build/ports/libressl-nyonhost/inst/usr/local"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "xbps: cloning" >&2
    git clone --depth 1 https://github.com/void-linux/xbps.git "$SRC"
fi

# zlib.pc does not exist in the sysroot; write a minimal one.
ZPC="$SYSROOT/usr/local/lib/pkgconfig/zlib.pc"
if [ ! -f "$ZPC" ]; then
    cat > "$ZPC" <<'EOF'
prefix=/usr/local
exec_prefix=${prefix}
libdir=${exec_prefix}/lib
includedir=${prefix}/include

Name: zlib
Description: compression library
Version: 1.3.1
Libs: -L${libdir} -lz
Cflags: -I${includedir}
EOF
fi

# XBPS configure queries the host pkg-config; point it at the cross
# sysroot+ssl trees so it finds our nyonOS libs, not the host's.
WRAP="$WORK/pkg-config-wrap"
mkdir -p "$WORK"
cat > "$WRAP" <<EOF
#!/bin/sh
out=""
skip=0
for a in "\$@"; do
    case "\$a" in
        "--define-variable=prefix=/usr")
            ;;
        *)
            out="\$out \$a"
            ;;
    esac
done
exec env PKG_CONFIG_PATH="$SYSROOT/usr/local/lib/pkgconfig:$SSLDIR/lib/pkgconfig" PKG_CONFIG_LIBDIR="$SYSROOT/usr/local/lib/pkgconfig:$SSLDIR/lib/pkgconfig" PKG_CONFIG_SYSTEM_LIBRARY_PATH="$SYSROOT/usr/local/lib" PKG_CONFIG_SYSTEM_INCLUDE_PATH="$SYSROOT/usr/local/include" pkg-config \$out
EOF
chmod +x "$WRAP"

# XBPS configure requires empty stderr from its flag tests; our ld
# always warns about missing .note.GNU-stack sections. Filter those.
CCFILT="$WORK/ccfilt"
cat > "$CCFILT" <<EOF
#!/bin/sh
REAL="$TC/toolchain-all/bin/x86_64-nyonos-gcc"
err=\$(mktemp)
"\$REAL" "\$@" 2>"\$err"
rc=\$?
grep -v -e 'missing .note.GNU-stack section implies executable stack' -e 'This behaviour is deprecated and will be removed in a future version of the linker' "\$err" >&2
rm -f "\$err"
exit \$rc
EOF
chmod +x "$CCFILT"

if [ ! -f "$SYSROOT/usr/local/lib/libarchive.a" ]; then
    bash "$ROOT/tools/build_libarchive.sh" >/dev/null
fi
if [ ! -f "$SSLDIR/lib/libssl.a" ]; then
    bash "$ROOT/tools/build_libressl.sh" >/dev/null
fi

python3 - "$SRC/lib/fetch/ftp.c" <<'PYEOF'
import sys

p = sys.argv[1]
s = open(p).read()
old = "#ifndef __linux__\n\tsin4->sin_len = sizeof(struct sockaddr_in);\n#endif"
new = ("#if !defined(__linux__) && !defined(__nyonos__)\n"
       "\tsin4->sin_len = sizeof(struct sockaddr_in);\n#endif")
if old in s:
    open(p, "w").write(s.replace(old, new, 1))
elif new not in s:
    sys.exit("ftp.c anchor missing: " + p)
PYEOF

cd "$SRC"

CC="$CCFILT" \
AR="$TC/toolchain16/bin/x86_64-nyonos-ar" \
RANLIB="$TC/toolchain16/bin/x86_64-nyonos-ranlib" \
PATH="$WORK:$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH" \
PKG_CONFIG="$WRAP" \
CPPFLAGS="--sysroot=$SYSROOT" \
CFLAGS="-O2 -g0 --sysroot=$SYSROOT" \
LDFLAGS="-L$SSLDIR/lib -L$SYSROOT/usr/local/lib" \
timeout 600 ./configure \
    --prefix=/usr/local \
    --build=x86_64-pc-linux-gnu \
    --host=x86_64-pc-nyonos \
    --target=x86_64-pc-nyonos >/dev/null

cat >> config.mk <<EOF
CPPFLAGS += -I\$(TOPDIR)/lib/portableproplib -I\$(TOPDIR)/lib/portableproplib/prop -I\$(TOPDIR)/lib/fetch
CPPFLAGS += -I$SSLDIR/include -I$SYSROOT/usr/local/include
LDFLAGS += -L$SSLDIR/lib -L$SYSROOT/usr/local/lib
STATIC_LIBS += $ROOT/build/ports/libarchive-nyonhost/build/.libs/libarchive.a $SSLDIR/lib/libssl.a $SSLDIR/lib/libcrypto.a $SYSROOT/usr/local/lib/libz.so
CFLAGS += -fPIC
COMPAT_OBJS += compat/humanize_number.o
LIBPROP_OBJS += portableproplib/rb.o
LDFLAGS += $ROOT/build/ports/libarchive-nyonhost/build/.libs/libarchive.a $SSLDIR/lib/libssl.a $SSLDIR/lib/libcrypto.a $SYSROOT/usr/local/lib/libz.so
LDFLAGS += $SYSROOT/usr/local/lib/libz.so $SYSROOT/usr/local/lib/libbz2.a $SYSROOT/usr/local/lib/liblzma.a $SYSROOT/usr/local/lib/libzstd.a
LDFLAGS += -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib:/usr/local/lib
EOF

timeout 2400 make -j6 >/dev/null
rm -rf "$INST"
timeout 600 make install DESTDIR="$INST" >/dev/null

rm -rf "$STAGE"
mkdir -p "$STAGE/usr"
cp -r "$INST/usr/local" "$STAGE/usr/"
rm -rf "$STAGE/usr/local/share/man" "$STAGE/usr/local/lib/libxbps.a"
for f in "$STAGE"/usr/local/bin/xbps-* "$STAGE"/usr/local/sbin/xbps-* \
         "$STAGE"/usr/local/lib/libxbps.so.6.0.0; do
    [ -f "$f" ] && "$TC/toolchain16/bin/x86_64-nyonos-strip" "$f"
done
ln -sf libxbps.so.6.0.0 "$STAGE/usr/local/lib/libxbps.so.6"
echo "built XBPS for nyonOS (stage: $STAGE/usr/local)"
