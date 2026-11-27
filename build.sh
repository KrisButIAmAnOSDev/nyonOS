#!/bin/bash
set -e
cd "$(dirname "$0")"

# Download and build Limine only if not already available
if [ ! -x "/tmp/limine-binary/limine" ]; then
    echo "Downloading and building Limine..."
    cd /tmp
    rm -rf limine-binary limine-binary.tar.gz
    curl -fL -o limine-binary.tar.gz https://github.com/Limine-Bootloader/Limine/releases/latest/download/limine-binary.tar.gz
    gunzip < limine-binary.tar.gz | tar -xf -
    make -C /tmp/limine-binary 2>/dev/null
    cd -
fi

echo "Creating bootable disk image..."
dd if=/dev/zero bs=1M count=64 of=nyonOS.img

awk 'BEGIN{printf "that my jarona"; for(i=0;i<2986;i++) printf "."}' > /tmp/nyonos-fs-test.txt
printf 'inner payload\n' > /tmp/nyonos-fs-inner.txt

EXT2_MB=${EXT2_MB:-512}
EXT2_STAGE=build/ext2-stage

rm -rf "$EXT2_STAGE" build/ext2.img
mkdir -p "$EXT2_STAGE/BIN" "$EXT2_STAGE/usr/share/terminfo" "$EXT2_STAGE/usr/lib" "$EXT2_STAGE/lib" "$EXT2_STAGE/SHM" "$EXT2_STAGE/test/SUB" "$EXT2_STAGE/test/docs" "$EXT2_STAGE/test/empty" "$EXT2_STAGE/etc" "$EXT2_STAGE/root"

MLIBC_LIBDIR=${NYONOS_MLIBC_LIBDIR:-/home/quan/kawkaw/nyonos-toolchain/sysroot/usr/local/lib}
if [ -f "$MLIBC_LIBDIR/ld.so" ] && [ -f "$MLIBC_LIBDIR/libc.so" ]; then
    cp "$MLIBC_LIBDIR/ld.so" "$EXT2_STAGE/usr/lib/ld.so"
    cp "$MLIBC_LIBDIR/ld.so" "$EXT2_STAGE/lib/ld.so"
    for lib in "$MLIBC_LIBDIR"/*.so; do
        cp "$lib" "$EXT2_STAGE/usr/lib/"
        cp "$lib" "$EXT2_STAGE/lib/"
    done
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
PRETTY_NAME="nyonOS 26.0"
VERSION_ID="26.0"
VERSION="26.0"
HOME_URL="https://github.com/kawkaw/nyonOS"
ANSI_COLOR="38;2;255;150;200"
EOF

printf 'nyon\n' > "$EXT2_STAGE/etc/hostname"

cat > "$EXT2_STAGE/etc/passwd" <<'EOF'
root:x:0:0:root:/root:/BIN/bash
nyon:x:1000:1000:nyon:/:/BIN/bash
testuser:x:1001:1001:testuser:/:/BIN/bash
EOF

printf 'nyonos\n' > "$EXT2_STAGE/etc/machine-id"

cat > "$EXT2_STAGE/etc/accounts" <<'EOF'
root:root
nyon:nyon123
testuser:testpass
EOF

cp /tmp/nyonos-fs-test.txt "$EXT2_STAGE/test/TEST.TXT"
cp /tmp/nyonos-fs-inner.txt "$EXT2_STAGE/test/SUB/INNER.TXT"
printf 'hello from ext2\nsecond line\n' > "$EXT2_STAGE/test/hello.txt"
printf '#!/BIN/BASH\necho SHELLSCRIPT: shebang works\necho SHELLSCRIPT: arg was $1\n' > "$EXT2_STAGE/test/TEST.SH"
chmod +x "$EXT2_STAGE/test/TEST.SH"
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

if [ -f src/user/bin/mandel ]; then
    PROGRAMS="$PROGRAMS mandel"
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

if [ -n "$BB_BIN" ] && [ -f "$BB_BIN" ]; then
    cp "$BB_BIN" "$EXT2_STAGE/BIN/busybox"
    BB_APPLETS="basename cat whoami cksum clear cmp comm cp cut date dd diff dirname du echo env expand expr false find grep head hexdump hostname id install kill ln ls md5sum mkdir mktemp more mv nl od printf printenv ps pwd readlink rev rm rmdir sed seq sha256sum shred sleep sort split stat sync tac tail tee test timeout touch tr true uname unexpand uniq wc which xargs yes"
    for applet in $BB_APPLETS; do
        ln -sf busybox "$EXT2_STAGE/BIN/$applet"
    done
fi

if [ -f ../bash/bash ]; then
    cp ../bash/bash "$EXT2_STAGE/BIN/bash"
    cp ../bash/bash "$EXT2_STAGE/BIN/BASH"
fi

NANO_BIN=$NYONOS_NANO
if [ -z "$NANO_BIN" ] && [ -f tools/nano.bin ]; then
    NANO_BIN=tools/nano.bin
fi

if [ -n "$NANO_BIN" ] && [ -f "$NANO_BIN" ]; then
    cp "$NANO_BIN" "$EXT2_STAGE/BIN/nano"
    cp "$NANO_BIN" "$EXT2_STAGE/BIN/NANO"
fi

FASTFETCH_BIN=$NYONOS_FASTFETCH
if [ -z "$FASTFETCH_BIN" ] && [ -f tools/fastfetch.bin ]; then
    FASTFETCH_BIN=tools/fastfetch.bin
fi
if [ -n "$FASTFETCH_BIN" ] && [ -f "$FASTFETCH_BIN" ]; then
    cp "$FASTFETCH_BIN" "$EXT2_STAGE/BIN/fastfetch"
else
    echo "fastfetch: no binary found, /BIN/FASTFETCH will be missing" >&2
fi

if [ -f tools/lua.bin ]; then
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
readelf -h /BIN/show2 | head -8
nm /BIN/show2
objdump -d /BIN/show2 | tail -6
echo "=== DONE ==="
SHEOF
fi

if [ -f tools/tcc.bin ]; then
    cp tools/tcc.bin "$EXT2_STAGE/BIN/tcc"
    mkdir -p "$EXT2_STAGE/usr/lib/tcc"
    if [ -f /home/quan/kawkaw/tcc-bootstrap/libtcc1.a ]; then
        cp /home/quan/kawkaw/tcc-bootstrap/libtcc1.a "$EXT2_STAGE/usr/lib/tcc/libtcc1.a"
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
    cp -r /home/quan/kawkaw/nyonos-toolchain/sysroot/usr/include/. "$EXT2_STAGE/usr/include/"
    if [ -f build/tcc-compat/tccdefs.h ]; then
        cp build/tcc-compat/tccdefs.h "$EXT2_STAGE/usr/include/tccdefs.h"
    fi
    for o in runmain.o bt-exe.o bt-log.o bcheck.o bcheck_run.o; do
        [ -f "build/ports/tcc/$o" ] && cp "build/ports/tcc/$o" "$EXT2_STAGE/usr/lib/tcc/$o"
    done
    for o in crt1.o crti.o crtn.o; do
        if [ -f "/home/quan/kawkaw/nyonos-toolchain/sysroot/usr/lib/$o" ]; then
            cp "/home/quan/kawkaw/nyonos-toolchain/sysroot/usr/lib/$o" "$EXT2_STAGE/usr/lib/$o"
        elif [ -f "/home/quan/kawkaw/nyonos-toolchain/toolchain16/lib/gcc/x86_64-nyonos/16.2.0/$o" ]; then
            cp "/home/quan/kawkaw/nyonos-toolchain/toolchain16/lib/gcc/x86_64-nyonos/16.2.0/$o" "$EXT2_STAGE/usr/lib/$o"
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

PATH=$PATH:/usr/sbin:/sbin sgdisk nyonOS.img -n 1:2048 -t 1:ef00 -m 1

mformat -i nyonOS.img@@1M -T 126976 -h 64 -s 32 ::
mmd -i nyonOS.img@@1M ::/EFI ::/EFI/BOOT ::/boot ::/boot/limine ::/limine 2>/dev/null

mcopy -i nyonOS.img@@1M bin/nyonOS ::/boot/
mcopy -i nyonOS.img@@1M limine.cfg ::/boot/limine/limine.conf
mcopy -i nyonOS.img@@1M limine.cfg ::/limine/limine.conf
mcopy -i nyonOS.img@@1M limine.cfg ::/boot/limine.conf
mcopy -i nyonOS.img@@1M /tmp/limine-binary/limine-bios.sys ::/boot/limine/
mcopy -i nyonOS.img@@1M /tmp/limine-binary/limine-bios.sys ::/boot/
mcopy -i nyonOS.img@@1M /tmp/limine-binary/limine-bios.sys ::/limine/
mcopy -i nyonOS.img@@1M /tmp/limine-binary/limine-bios.sys ::/
mcopy -i nyonOS.img@@1M /tmp/limine-binary/BOOTX64.EFI ::/EFI/BOOT/
mcopy -i nyonOS.img@@1M /tmp/limine-binary/BOOTIA32.EFI ::/EFI/BOOT/

/tmp/limine-binary/limine bios-install nyonOS.img

echo "=== Build Complete ==="
echo "Boot with: qemu-system-x86_64 -drive format=raw,file=nyonOS.img -drive format=raw,file=build/ext2.img"
