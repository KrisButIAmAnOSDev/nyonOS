#!/bin/bash
set -e
cd "$(dirname "$0")"

LIMINE_DIR="$PWD/build/limine-binary"
TC="${NYONOS_TOOLCHAIN:-$PWD/../nyonos-toolchain}"

# Ports are opt-in (Makefile PORTS=).
NYONOS_PORTS=${NYONOS_PORTS:-"runit busybox bash"}
have_port() {
    case " $NYONOS_PORTS " in
        *" $1 "*) return 0 ;;
        *) [ "$NYONOS_PORTS" = "all" ] && return 0; return 1 ;;
    esac
}

# Download and build Limine only if not already available
if [ ! -x "$LIMINE_DIR/limine" ]; then
    echo "Downloading and building Limine..."
    mkdir -p build
    cd build
    rm -rf limine-binary limine-binary.tar.gz
    curl -fL -o limine-binary.tar.gz https://github.com/Limine-Bootloader/Limine/releases/latest/download/limine-binary.tar.gz
    gunzip < limine-binary.tar.gz | tar -xf -
    make -C limine-binary 2>/dev/null
    cd -
fi

echo "Creating bootable disk image..."
BOOT_MB=${BOOT_MB:-64}
DISK_MB=$((BOOT_MB + ${EXT2_MB:-512} + 12))
DISK_SECT=$((DISK_MB * 2048))
BIOS_START=2048
BIOS_END=4095
EFI_START=4096
EFI_END=$((EFI_START + BOOT_MB * 2048 - 1))
ROOT_START=$((EFI_END + 1))
ROOT_END=$((DISK_SECT - 34))
dd if=/dev/zero bs=1M count=$DISK_MB of=nyonOS.img status=none
sgdisk --clear \
    -n 1:$BIOS_START:$BIOS_END -t 1:ef02 \
    -n 2:$EFI_START:$EFI_END -t 2:ef00 \
    -n 3:$ROOT_START:$ROOT_END -t 3:8300 \
    nyonOS.img > /dev/null

awk 'BEGIN{printf "that my jarona"; for(i=0;i<2986;i++) printf "."}' > build/nyonos-fs-test.txt
printf 'inner payload\n' > build/nyonos-fs-inner.txt

EXT2_MB=${EXT2_MB:-512}
EXT2_STAGE=build/ext2-stage

rm -rf "$EXT2_STAGE" build/ext2.img
mkdir -p "$EXT2_STAGE/BIN" "$EXT2_STAGE/usr/share/terminfo" "$EXT2_STAGE/usr/lib" "$EXT2_STAGE/lib" "$EXT2_STAGE/test/SUB" "$EXT2_STAGE/test/docs" "$EXT2_STAGE/test/empty" "$EXT2_STAGE/etc" "$EXT2_STAGE/root" "$EXT2_STAGE/tmp" "$EXT2_STAGE/run" "$EXT2_STAGE/var/empty" "$EXT2_STAGE/var/log"
chmod 1777 "$EXT2_STAGE/tmp"

MLIBC_LIBDIR=${NYONOS_MLIBC_LIBDIR:-$TC/sysroot/usr/local/lib}
if [ -f "$MLIBC_LIBDIR/ld.so" ] && [ -f "$MLIBC_LIBDIR/libc.so" ]; then
    cp "$MLIBC_LIBDIR/ld.so" "$EXT2_STAGE/usr/lib/ld.so"
    cp "$MLIBC_LIBDIR/ld.so" "$EXT2_STAGE/lib/ld.so"
    for lib in "$MLIBC_LIBDIR"/*.so; do
        cp "$lib" "$EXT2_STAGE/usr/lib/"
        cp "$lib" "$EXT2_STAGE/lib/"
    done
    strip "$EXT2_STAGE/usr/lib/libc.so" "$EXT2_STAGE/lib/libc.so" 2>/dev/null || true
    strip "$EXT2_STAGE/usr/lib/ld.so" "$EXT2_STAGE/lib/ld.so" 2>/dev/null || true
    ln -sf ld.so "$EXT2_STAGE/lib/ld64.so.1"
fi
if [ -f src/user/libtest.so ]; then
    cp src/user/libtest.so "$EXT2_STAGE/usr/lib/libtest.so"
fi
NCROOT=build/ports/ncroot/usr/lib
if [ -f "$NCROOT/libncurses.so.6.5" ]; then
    cp -a "$NCROOT"/libncurses.so* "$EXT2_STAGE/usr/lib/"
    cp -a "$NCROOT"/libncursesw.so* "$EXT2_STAGE/usr/lib/"
fi

cat > "$EXT2_STAGE/etc/os-release" <<'EOF'
NAME="nyonOS"
ID=nyonos
PRETTY_NAME="nyonOS 26.2"
VERSION_ID="26.2"
VERSION="26.2"
HOME_URL="https://github.com/kawkaw/nyonOS"
ANSI_COLOR="38;2;255;150;200"
EOF

printf 'nyon\n' > "$EXT2_STAGE/etc/hostname"

printf 'nameserver 10.0.2.3\n' > "$EXT2_STAGE/etc/resolv.conf"
cat > "$EXT2_STAGE/etc/services" <<'EOF'
domain 53/udp
domain 53/tcp
EOF

cat > "$EXT2_STAGE/etc/passwd" <<'EOF'
root:x:0:0:root:/root:/BIN/bash
nyon:x:1000:1000:nyon:/:/BIN/bash
testuser:x:1001:1001:testuser:/:/BIN/bash
sshd:x:74:74:Privilege separated SSH:/var/empty:/BIN/false
EOF

printf '/BIN/bash\n' > "$EXT2_STAGE/etc/shells"
printf 'root:x:0:\nnyon:x:1000:\ntestuser:x:1001:\nsshd:x:74:\n' > "$EXT2_STAGE/etc/group"
printf 'nyonos\n' > "$EXT2_STAGE/etc/machine-id"

cat > "$EXT2_STAGE/etc/accounts" <<'EOF'
root:root
nyon:nyon123
testuser:testpass
EOF
chmod 600 "$EXT2_STAGE/etc/accounts"

cp build/nyonos-fs-test.txt "$EXT2_STAGE/test/TEST.TXT"
cp build/nyonos-fs-inner.txt "$EXT2_STAGE/test/SUB/INNER.TXT"
printf 'hello from ext2\nsecond line\n' > "$EXT2_STAGE/test/hello.txt"
printf '#!/BIN/BASH\necho SHELLSCRIPT: shebang works\necho SHELLSCRIPT: arg was $1\n' > "$EXT2_STAGE/test/TEST.SH"
chmod +x "$EXT2_STAGE/test/TEST.SH"
if [ "${BOOT_TESTS:-0}" = "1" ]; then
    : > "$EXT2_STAGE/test/BOOTTEST"
fi
printf 'nested file content\n' > "$EXT2_STAGE/test/docs/nested.txt"
printf 'deep\n' > "$EXT2_STAGE/test/docs/deep.txt"
head -c 200000 /dev/urandom > "$EXT2_STAGE/test/big.bin"
ln -s hello.txt "$EXT2_STAGE/test/link.txt"
ln -s docs/nested.txt "$EXT2_STAGE/test/docs/dlink.txt"

make -C src/user >/dev/null

PROGRAMS="hello fdtest mmtest forktest pipetest fstest fd2test evtest fbtest devtest"
if [ -f src/user/bin/systest ]; then
    PROGRAMS="$PROGRAMS systest"
fi
if [ -f src/user/bin/asynctest ]; then
    PROGRAMS="$PROGRAMS asynctest"
fi
if [ -f src/user/bin/mmaptest ]; then
    PROGRAMS="$PROGRAMS mmaptest"
fi
if [ -f src/user/bin/tcptest ]; then
    PROGRAMS="$PROGRAMS tcptest"
fi
if [ -f src/user/bin/sshtest ]; then
    PROGRAMS="$PROGRAMS sshtest"
fi
if [ -f src/user/bin/ptytest ]; then
    PROGRAMS="$PROGRAMS ptytest"
fi
if [ -f src/user/bin/gcctest ]; then
    PROGRAMS="$PROGRAMS gcctest"
fi
if [ -f src/user/bin/nanotest ]; then
    PROGRAMS="$PROGRAMS nanotest"
fi
if [ -f src/user/bin/pythontest ]; then
    PROGRAMS="$PROGRAMS pythontest"
fi
if [ -f src/user/bin/osstest ]; then
    PROGRAMS="$PROGRAMS osstest"
fi
if [ -f src/user/bin/fifotest ]; then
    PROGRAMS="$PROGRAMS fifotest"
fi
if [ -f src/user/bin/runittest ]; then
    PROGRAMS="$PROGRAMS runittest"
fi
if [ -f src/user/bin/cttytest ]; then
    PROGRAMS="$PROGRAMS cttytest"
fi
if [ -f src/user/bin/linkstest ]; then
    PROGRAMS="$PROGRAMS linkstest"
fi
for pw in reboot poweroff halt shutdown; do
    if [ -f "src/user/bin/$pw" ]; then
        PROGRAMS="$PROGRAMS $pw"
    fi
done
if [ -f src/user/bin/svlogtest ]; then
    PROGRAMS="$PROGRAMS svlogtest"
fi
if [ -f src/user/bin/logdaemon ]; then
    PROGRAMS="$PROGRAMS logdaemon"
fi
if [ -f src/user/bin/xbpstest ]; then
    PROGRAMS="$PROGRAMS xbpstest"
fi
if [ -f src/user/bin/tmpfstest ]; then
    PROGRAMS="$PROGRAMS tmpfstest"
fi
if [ -f src/user/bin/inotifytest ]; then
    PROGRAMS="$PROGRAMS inotifytest"
fi
if [ -f src/user/bin/pidfdtest ]; then
    PROGRAMS="$PROGRAMS pidfdtest"
fi
if [ -d build/xbps-repo ]; then
    mkdir -p "$EXT2_STAGE/test/xbpsrepo"
    cp build/xbps-repo/hello-1.0_1.x86_64.xbps \
       build/xbps-repo/hello-1.0_1.x86_64.xbps.sig2 \
       build/xbps-repo/x86_64-repodata \
       build/xbps-repo/seed-key.plist \
       build/xbps-repo/keyfile-name.txt \
       "$EXT2_STAGE/test/xbpsrepo/"
fi
if [ -f src/user/bin/cpptest ]; then
    PROGRAMS="$PROGRAMS cpptest"
fi
if [ -f src/user/bin/nyonsound ]; then
    PROGRAMS="$PROGRAMS nyonsound"
fi
if [ -f src/user/bin/thrkill ]; then
    PROGRAMS="$PROGRAMS thrkill"
fi
if [ -f src/user/bin/sdldemo ]; then
    PROGRAMS="$PROGRAMS sdldemo"
fi
if [ -f src/user/bin/sdlcube ]; then
    PROGRAMS="$PROGRAMS sdlcube"
fi
if [ -f src/user/bin/screentest2 ]; then
    PROGRAMS="$PROGRAMS screentest2"
fi
if [ -f src/user/bin/screentest ]; then
    PROGRAMS="$PROGRAMS screentest"
fi
if [ -f src/user/bin/gfxtest ]; then
    PROGRAMS="$PROGRAMS gfxtest"
fi
if [ -f src/user/bin/sdltest ]; then
    PROGRAMS="$PROGRAMS sdltest"
fi
if [ -f src/user/bin/bc ]; then
    PROGRAMS="$PROGRAMS bc"
fi
if [ -f src/user/bin/ztest ]; then
    PROGRAMS="$PROGRAMS ztest"
fi
if [ -f src/user/bin/tinygltest ]; then
    PROGRAMS="$PROGRAMS tinygltest"
fi
if [ -f src/user/bin/tinygldemo ]; then
    PROGRAMS="$PROGRAMS tinygldemo"
fi
if [ -f src/user/bin/playfile ]; then
    PROGRAMS="$PROGRAMS playfile"
fi
if [ -f tools/libz.so ]; then
    cp tools/libz.so "$EXT2_STAGE/usr/lib/libz.so"
fi
if { have_port sdl || have_port butterscotch; } && [ -f tools/libSDL2.so ]; then
    cp tools/libSDL2.so "$EXT2_STAGE/usr/lib/libSDL2.so"
    ln -sf libSDL2.so "$EXT2_STAGE/usr/lib/libSDL2-2.0.so.0"
fi
if have_port butterscotch && [ -x tools/butterscotch-nyonhost/usr/local/bin/butterscotch ]; then
    mkdir -p "$EXT2_STAGE/usr/local/bin"
    cp tools/butterscotch-nyonhost/usr/local/bin/butterscotch "$EXT2_STAGE/usr/local/bin/"
    if [ -f tools/butterscotch-nyonhost/usr/local/share/licenses/butterscotch/LICENSE ]; then
        mkdir -p "$EXT2_STAGE/usr/local/share/licenses/butterscotch"
        cp tools/butterscotch-nyonhost/usr/local/share/licenses/butterscotch/LICENSE \
            "$EXT2_STAGE/usr/local/share/licenses/butterscotch/"
    fi
    if [ -f build/ports/games/data.win ]; then
        mkdir -p "$EXT2_STAGE/test/butterscotch"
        cp build/ports/games/data.win "$EXT2_STAGE/test/butterscotch/data.win"
    fi
fi
if have_port tinygl && [ -d tools/tinygl-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/tinygl-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
fi
if [ -f src/user/bin/audiotest ]; then
    PROGRAMS="$PROGRAMS audiotest"
fi
if [ -f src/user/bin/chmodtest ]; then
    PROGRAMS="$PROGRAMS chmodtest"
fi
if [ -f src/user/bin/who ]; then
    PROGRAMS="$PROGRAMS who"
fi
if [ -f src/user/bin/dsotest ]; then
    PROGRAMS="$PROGRAMS dsotest"
fi
if [ -f src/user/bin/shmtest ]; then
    PROGRAMS="$PROGRAMS shmtest"
fi
if [ -f src/user/bin/nstest ]; then
    PROGRAMS="$PROGRAMS nstest"
fi
if [ -f src/user/bin/tlstest2 ]; then
    PROGRAMS="$PROGRAMS tlstest2"
fi
if [ -f src/user/bin/demandtest ]; then
    PROGRAMS="$PROGRAMS demandtest"
fi
if [ -f src/user/bin/init ]; then
    PROGRAMS="$PROGRAMS init"
fi
if [ -f src/user/bin/login ]; then
    PROGRAMS="$PROGRAMS login"
fi
if [ -f src/user/bin/permtest ]; then
    PROGRAMS="$PROGRAMS permtest"
fi
if [ -f src/user/bin/dltest ]; then
    PROGRAMS="$PROGRAMS dltest"
fi
if [ -f src/user/bin/dynhello ]; then
    PROGRAMS="$PROGRAMS dynhello"
fi
if [ -f src/user/bin/mhello ]; then
    PROGRAMS="$PROGRAMS mhello"
fi
if [ -f src/user/bin/sdtest ]; then
    PROGRAMS="$PROGRAMS sdtest"
fi
if [ -f src/user/bin/thrtest ]; then
    PROGRAMS="$PROGRAMS thrtest"
fi
if [ -f src/user/bin/exectest ]; then
    PROGRAMS="$PROGRAMS exectest"
fi

if [ -f src/user/bin/fdprobe ]; then
    PROGRAMS="$PROGRAMS fdprobe"
fi

if [ -f src/user/bin/tlstest ]; then
    PROGRAMS="$PROGRAMS tlstest"
fi

if [ -f src/user/bin/procfstest ]; then
    PROGRAMS="$PROGRAMS procfstest"
fi

if [ -f src/user/bin/clktest ]; then
    PROGRAMS="$PROGRAMS clktest"
fi

if [ -f src/user/bin/sigtest ]; then
    PROGRAMS="$PROGRAMS sigtest"
fi

for prog in $PROGRAMS; do
    if [ ! -f "src/user/bin/$prog" ]; then
        echo "src/user/bin/$prog missing, cannot stage user programs" >&2
        exit 1
    fi
done

for prog in $PROGRAMS; do
    cp "src/user/bin/$prog" "$EXT2_STAGE/BIN/$prog"
done

BB_BIN=$NYONOS_BUSYBOX
if [ -z "$BB_BIN" ] && [ -f ../busybox/busybox ]; then
    BB_BIN=../busybox/busybox
fi

if have_port busybox && [ -n "$BB_BIN" ] && [ -f "$BB_BIN" ]; then
    cp "$BB_BIN" "$EXT2_STAGE/BIN/busybox"
    BB_APPLETS="basename cat whoami cksum clear cmp comm cp cut date dd diff dirname du echo env expand expr false find grep head hexdump hostname id install kill ln ls md5sum mkdir mktemp more mv nl od ping printf printenv ps pwd readlink rev rm rmdir sed seq sha256sum shred sleep sort split stat sync tac tail tee test timeout touch tr true uname unexpand uniq wc which xargs yes"
    for applet in $BB_APPLETS; do
        ln -sf busybox "$EXT2_STAGE/BIN/$applet"
    done
fi

if have_port bash && [ -f ../bash/bash ]; then
    cp ../bash/bash "$EXT2_STAGE/BIN/bash"
    cp ../bash/bash "$EXT2_STAGE/BIN/BASH"
fi

NANO_BIN=$NYONOS_NANO
if [ -z "$NANO_BIN" ] && [ -f tools/nano.bin ]; then
    NANO_BIN=tools/nano.bin
fi

if have_port nano && [ -n "$NANO_BIN" ] && [ -f "$NANO_BIN" ]; then
    cp "$NANO_BIN" "$EXT2_STAGE/BIN/nano"
    cp "$NANO_BIN" "$EXT2_STAGE/BIN/NANO"
fi

FASTFETCH_BIN=$NYONOS_FASTFETCH
if [ -z "$FASTFETCH_BIN" ] && [ -f tools/fastfetch.bin ]; then
    FASTFETCH_BIN=tools/fastfetch.bin
fi
if have_port fastfetch && [ -n "$FASTFETCH_BIN" ] && [ -f "$FASTFETCH_BIN" ]; then
    cp "$FASTFETCH_BIN" "$EXT2_STAGE/BIN/fastfetch"
fi

if have_port dropbear; then
    for db in dropbear dropbearkey dbclient dropbearconvert; do
        if [ -f tools/$db.bin ]; then
            cp tools/$db.bin "$EXT2_STAGE/BIN/$db"
        fi
    done
fi

if have_port gcc && [ -d tools/gcc-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/gcc-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
fi

if have_port cpython && [ -d tools/cpython-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/cpython-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
fi

if have_port openssh && [ -d tools/openssh-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/openssh-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
fi

if [ -f build/ports/libressl-nyonhost/inst/usr/local/bin/openssl ]; then
    mkdir -p "$EXT2_STAGE/usr/local/bin"
    cp build/ports/libressl-nyonhost/inst/usr/local/bin/openssl "$EXT2_STAGE/usr/local/bin/openssl"
fi

if have_port links && [ -d tools/links-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/links-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
fi

if have_port xbps && [ -d tools/xbps-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/xbps-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
    if [ -f "$EXT2_STAGE/usr/local/share/xbps.d/00-repository-main.conf" ]; then
        echo "# nyonOS: no default repository configured" \
            > "$EXT2_STAGE/usr/local/share/xbps.d/00-repository-main.conf"
    fi
    mkdir -p "$EXT2_STAGE/usr/local/etc/xbps.d"
fi

if have_port runit && [ -d tools/runit-nyonhost/usr/local ]; then
    mkdir -p "$EXT2_STAGE/usr/local"
    cp -r tools/runit-nyonhost/usr/local/. "$EXT2_STAGE/usr/local/"
    if [ -f "$EXT2_STAGE/usr/local/bin/runit" ]; then
        if [ -f "$EXT2_STAGE/BIN/init" ]; then
            cp "$EXT2_STAGE/BIN/init" "$EXT2_STAGE/BIN/init.old"
        fi
        cp "$EXT2_STAGE/usr/local/bin/runit" "$EXT2_STAGE/BIN/init"
    fi
    if [ -f "$EXT2_STAGE/usr/local/bin/runit-init" ]; then
        cp "$EXT2_STAGE/usr/local/bin/runit-init" "$EXT2_STAGE/BIN/runit-init"
    fi
    mkdir -p "$EXT2_STAGE/etc/runit" "$EXT2_STAGE/service/login"
    cat > "$EXT2_STAGE/etc/runit/1" <<'EOF'
#!/BIN/BASH
PATH=/usr/local/bin:/usr/local/sbin:/BIN:/usr/bin
export PATH
true
EOF
    cat > "$EXT2_STAGE/etc/runit/2" <<'EOF'
#!/BIN/BASH
PATH=/usr/local/bin:/usr/local/sbin:/BIN:/usr/bin
export PATH
exec /usr/local/bin/runsvdir /service
EOF
    cat > "$EXT2_STAGE/etc/runit/3" <<'EOF'
#!/BIN/BASH
exit 0
EOF
    cat > "$EXT2_STAGE/service/login/run" <<'EOF'
#!/BIN/BASH
/BIN/sleep 1
exec /BIN/login
EOF
    chmod 755 "$EXT2_STAGE/etc/runit/1" "$EXT2_STAGE/etc/runit/2" "$EXT2_STAGE/etc/runit/3" \
        "$EXT2_STAGE/service/login/run"
fi

if have_port lua && [ -f tools/lua.bin ]; then
    cp tools/lua.bin "$EXT2_STAGE/BIN/lua"
fi

if [ -d build/binutils-native ]; then
    for tool in as ld objdump readelf nm ar strip objcopy size strings ranlib addr2line; do
        if [ -f "build/binutils-native/$tool" ]; then
            cp "build/binutils-native/$tool" "$EXT2_STAGE/BIN/$tool"
        fi
    done
    cat > "$EXT2_STAGE/test/test.s" <<'ASEOF'
.text
.globl _start
_start:
    mov $16, %rax
    mov $42, %rdi
    syscall
ASEOF
    cat > "$EXT2_STAGE/test/host.c" <<'CEOF'
extern int add(int a, int b);
int main(void) { return add(40, 2); }
CEOF
    cat > "$EXT2_STAGE/test/host.s" <<'ASEOF'
.text
.globl _start
.globl add
_start:
    call main
    mov %rax, %rdi
    mov $16, %rax
    syscall
add:
    mov %edi, %eax
    add %esi, %eax
    ret
ASEOF
    if [ -f build/ports/test.mp3 ]; then
        cp build/ports/test.mp3 "$EXT2_STAGE/test/test.mp3"
    fi
    if [ -f build/ports/nyon.mp3 ]; then
        cp build/ports/nyon.mp3 "$EXT2_STAGE/test/nyon.mp3"
    elif [ -f "$HOME/Downloads/nyon.mp3" ]; then
        cp "$HOME/Downloads/nyon.mp3" "$EXT2_STAGE/test/nyon.mp3"
    fi
    cat > "$EXT2_STAGE/test/Makefile" <<'MKEOF'
all: gmhello

gmhello: gmhello.o
	tcc -o gmhello gmhello.o

gmhello.o: gmhello.c
	tcc -c gmhello.c -o gmhello.o
MKEOF
    printf '#include <stdio.h>\nint main(void){printf("GMAKE BUILT THIS\\n");return 0;}\n' > "$EXT2_STAGE/test/gmhello.c"
    cat > "$EXT2_STAGE/test/showcase.sh" <<'SHEOF'
echo "=== WHO shared memory ==="
who
echo "=== LUA ==="
lua -e 'print("LUA", 6*7)'
echo "=== TCC dynamic ==="
tcc -o /BIN/show1 /test/tcctest.c && /BIN/show1
echo "=== TCC BINUTILS selfhost ==="
tcc -c /test/host.c -o /test/host.o
as -o /test/host2.o /test/host.s
ar rcs /test/libhost.a /test/host2.o
ld -o /BIN/show2 /test/host.o /test/libhost.a
/BIN/show2
echo SELFHOST_EXIT=$?
echo "=== INSPECT ==="
readelf -h /BIN/show2
nm /BIN/show2
echo "=== COREDUMP ==="
readelf -h /test/core
readelf -n /test/core
echo "=== DONE ==="
SHEOF
fi

if have_port micropython && [ -f tools/micropython.bin ]; then
    cp tools/micropython.bin "$EXT2_STAGE/BIN/micropython"
    cat > "$EXT2_STAGE/test/mptest.py" <<'PYEOF'
x = [i * i for i in range(10)]
print("sum:", sum(x))
d = {"a": 1, "b": 2}
print("dict:", d["a"] + d["b"])
try:
    raise ValueError("test")
except Exception as e:
    print("caught:", str(e))
s = "hello" + " world"
print("str:", s, len(s))
class A:
    def __init__(self, v): self.v = v
    def get(self): return self.v
print("class:", A(42).get())
PYEOF
fi

if have_port gnumake && [ -f tools/gnumake.bin ]; then
    cp tools/gnumake.bin "$EXT2_STAGE/BIN/gmake"
fi

if have_port tcc && [ -f tools/tcc.bin ]; then
    cp tools/tcc.bin "$EXT2_STAGE/BIN/tcc"
    mkdir -p "$EXT2_STAGE/usr/lib/tcc/include" "$EXT2_STAGE/usr/include"
    if [ -d build/ports/tcc/include ]; then
        cp build/ports/tcc/include/*.h "$EXT2_STAGE/usr/lib/tcc/include/"
        cp build/ports/tcc/include/*.h "$EXT2_STAGE/usr/include/"
    fi
    mkdir -p "$EXT2_STAGE/usr/lib/tcc"
    if [ -f "$PWD/../tcc-bootstrap/libtcc1.a" ]; then
        cp "$PWD/../tcc-bootstrap/libtcc1.a" "$EXT2_STAGE/usr/lib/tcc/libtcc1.a"
    fi
    printf '#include <stdio.h>\nint main(void){printf("tcc + libc hello\\n");return 0;}\n' > "$EXT2_STAGE/test/hello_tcc.c"
    cat > "$EXT2_STAGE/test/tcctest.c" <<'CEOF'
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
static int cmp(const void *a, const void *b){return *(const int*)a-*(const int*)b;}
int main(void){
    char s[32]; strcpy(s,"hello"); strcat(s," world");
    printf("str: %s len=%d cmp=%d\n",s,(int)strlen(s),strcmp(s,"hello world"));
    memset(s,0,32); memcpy(s,"copied",6); printf("mem: %s\n",s);
    int *p=malloc(4*sizeof(int)); p[0]=3;p[1]=1;p[2]=4;p[3]=2;
    qsort(p,4,sizeof(int),cmp); printf("sort: %d%d%d%d\n",p[0],p[1],p[2],p[3]); free(p);
    printf("math: %d %d %d\n",(int)sqrt(16.0),(int)abs(-7),(int)pow(2,10));
    printf("time: %d\n",(int)(time(0)>0));
    printf("sprintf: "); char b[32]; sprintf(b,"%d-%s",42,"ok"); printf("%s\n",b);
    return 0;
}
CEOF
    cat > "$EXT2_STAGE/test/tcctest2.c" <<'CEOF'
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
static long fact(int n){return n<=1?1:n*fact(n-1);}
static int add(int a,int b){return a+b;}
static int mul(int a,int b){return a*b;}
struct point{int x,y;};
int main(void){
    int a,b; sscanf("12 34","%d %d",&a,&b); printf("sscanf: %d %d\n",a,b);
    char b2[32]; snprintf(b2,sizeof b2,"%s=%d","x",99); printf("snprintf: %s\n",b2);
    printf("ctype: %d%d%d%d\n",isalpha('A'),isdigit('7'),toupper('a'),isspace(' '));
    char *end; long v=strtol("123xyz",&end,10); printf("strtol: %ld %s\n",v,end);
    printf("atoi: %d\n",atoi("-42"));
    printf("fact: %ld\n",fact(10));
    int (*ops[2])(int,int)={add,mul}; printf("fnptr: %d %d\n",ops[0](3,4),ops[1](3,4));
    struct point p={3,4}; printf("struct: %d %d\n",p.x,p.y);
    FILE *f=fopen("/test/tccout.txt","w"); if(f){fprintf(f,"file line %d\n",7);fclose(f);}
    f=fopen("/test/tccout.txt","r"); if(f){char ln[64];fgets(ln,sizeof ln,f);printf("file: %s",ln);fclose(f);}
    printf("float: %.2f\n",3.14159);
    return 0;
}
CEOF
    mkdir -p "$EXT2_STAGE/usr/include"
    if [ -d "$TC/sysroot/usr/include" ]; then
        cp -r "$TC/sysroot/usr/include/." "$EXT2_STAGE/usr/include/"
    fi
    if [ -f build/tcc-compat/tccdefs.h ]; then
        cp build/tcc-compat/tccdefs.h "$EXT2_STAGE/usr/include/tccdefs.h"
    fi
    for o in runmain.o bt-exe.o bt-log.o bcheck.o bcheck_run.o; do
        [ -f "build/ports/tcc/$o" ] && cp "build/ports/tcc/$o" "$EXT2_STAGE/usr/lib/tcc/$o"
    done
    for o in crt1.o crti.o crtn.o; do
        if [ -f "$TC/sysroot/usr/lib/$o" ]; then
            cp "$TC/sysroot/usr/lib/$o" "$EXT2_STAGE/usr/lib/$o"
        elif [ -f "$TC/toolchain16/lib/gcc/x86_64-nyonos/16.2.0/$o" ]; then
            cp "$TC/toolchain16/lib/gcc/x86_64-nyonos/16.2.0/$o" "$EXT2_STAGE/usr/lib/$o"
        fi
    done
fi

TERMINFO_DIR=$NYONOS_TERMINFO
if [ -z "$TERMINFO_DIR" ] && [ -d tools/terminfo ]; then
    TERMINFO_DIR=tools/terminfo
fi

if [ -n "$TERMINFO_DIR" ] && [ -d "$TERMINFO_DIR" ]; then
    cp -r "$TERMINFO_DIR"/. "$EXT2_STAGE/usr/share/terminfo/" 2>/dev/null || true
fi

dd if=/dev/zero of=build/ext2.img bs=1M count=$EXT2_MB 2>/dev/null
mke2fs -q -t ext2 -b 1024 -I 128 -d "$EXT2_STAGE" \
    -O ^resize_inode,^dir_index,^filetype,^ext_attr,^sparse_super,^large_file,^huge_file,^dir_nlink,^extra_isize,^metadata_csum,^orphan_file,^64bit,^has_journal \
    build/ext2.img 2>/dev/null || mke2fs -q -t ext2 -b 1024 -I 128 -d "$EXT2_STAGE" build/ext2.img

if command -v debugfs >/dev/null 2>&1; then
    debugfs -w -R 'set_inode_field /var/empty uid 0' build/ext2.img >/dev/null 2>&1 || true
    debugfs -w -R 'set_inode_field /var/empty gid 0' build/ext2.img >/dev/null 2>&1 || true
    debugfs -w -R 'set_inode_field /root uid 0' build/ext2.img >/dev/null 2>&1 || true
    debugfs -w -R 'set_inode_field /root gid 0' build/ext2.img >/dev/null 2>&1 || true
fi

dd if=build/ext2.img of=nyonOS.img bs=512 seek=$ROOT_START conv=notrunc status=none

mformat -i nyonOS.img@@2M -h 64 -s 32 ::
mmd -i nyonOS.img@@2M ::/EFI ::/EFI/BOOT ::/boot ::/boot/limine ::/limine 2>/dev/null

mcopy -i nyonOS.img@@2M bin/nyonOS ::/boot/
mcopy -i nyonOS.img@@2M limine.cfg ::/boot/limine/limine.conf
mcopy -i nyonOS.img@@2M limine.cfg ::/limine/limine.conf
mcopy -i nyonOS.img@@2M limine.cfg ::/boot/limine.conf
mcopy -i nyonOS.img@@2M $LIMINE_DIR/limine-bios.sys ::/boot/limine/
mcopy -i nyonOS.img@@2M $LIMINE_DIR/limine-bios.sys ::/boot/
mcopy -i nyonOS.img@@2M $LIMINE_DIR/limine-bios.sys ::/limine/
mcopy -i nyonOS.img@@2M $LIMINE_DIR/limine-bios.sys ::/
mcopy -i nyonOS.img@@2M $LIMINE_DIR/BOOTX64.EFI ::/EFI/BOOT/
mcopy -i nyonOS.img@@2M $LIMINE_DIR/BOOTIA32.EFI ::/EFI/BOOT/

$LIMINE_DIR/limine bios-install nyonOS.img 1

echo "=== Build Complete ==="
echo "Boot with: qemu-system-x86_64 -drive format=raw,file=nyonOS.img"
