#!/bin/bash
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
TC="$ROOT/../nyonos-toolchain"
SYSROOT="$TC/sysroot"
SRC="$ROOT/build/ports/admin/runit-2.3.1"
ARCHIVE="$ROOT/build/ports/runit.tar.gz"
STAGE="$ROOT/tools/runit-nyonhost"
export PATH="$TC/toolchain-all/bin:$TC/toolchain16/bin:$PATH"

if [ ! -f "$SRC/src/Makefile" ]; then
    mkdir -p "$ROOT/build/ports"
    echo "runit: downloading 2.3.1" >&2
    curl -fsSL -o "$ARCHIVE" https://smarden.org/runit/runit-2.3.1.tar.gz
    tar xzf "$ARCHIVE" -C "$ROOT/build/ports"
fi

python3 - "$SRC/src" "$TC" <<'PYEOF'
import sys

src = sys.argv[1]
TC = sys.argv[2]
CC = "ccache " + TC + "/toolchain-all/bin/x86_64-nyonos-gcc"


def replace_once(rel, old, new):
    p = src + "/" + rel
    s = open(p).read()
    if new in s:
        return
    n = s.count(old)
    if n != 1:
        sys.exit("%s: anchor found %d times, expected 1" % (rel, n))
    open(p, "w").write(s.replace(old, new, 1))


conf_cc = (CC + " --sysroot=" + TC + "/sysroot -O2 -g0 -D_GNU_SOURCE -fPIE")
conf_ld = (CC + " --sysroot=" + TC + "/sysroot"
           " -L" + TC + "/sysroot/usr/local/lib"
           " -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib")

p = src + "/conf-cc"
s = open(p).read()
if conf_cc not in s:
    lines = s.split("\n")
    lines[0] = conf_cc
    open(p, "w").write("\n".join(lines))

p = src + "/conf-ld"
s = open(p).read()
if conf_ld not in s:
    lines = s.split("\n")
    lines[0] = conf_ld
    open(p, "w").write("\n".join(lines))

p = src + "/runsv.c"
s = open(p).read()
if "sv_signal(s, " not in s:
    open(p, "w").write(s.replace("kill(s->pid, ", "sv_signal(s, "))
replace_once("runsv.c", "#include <sys/stat.h>\n",
             "#include <sys/stat.h>\n#include <sys/pidfd.h>\n")
replace_once("runsv.c", "  int islog;\n};",
             "  int islog;\n  int pidfd;\n};")
replace_once("runsv.c", "void stopservice(struct svdir *);\n",
             "void stopservice(struct svdir *);\n\n"
             "void sv_signal(struct svdir *s, int sig) {\n"
             "  if (s->pidfd >= 0)\n"
             "    if (pidfd_send_signal(s->pidfd, sig, 0, 0) == 0) return;\n"
             "  if (s->pid) kill(s->pid, sig);\n"
             "}\n")
replace_once("runsv.c",
             "  if (chdir(dir) == -1) fatal(\"unable to change to directory\");\n"
             "  svd[0].pid =0;\n",
             "  if (chdir(dir) == -1) fatal(\"unable to change to directory\");\n"
             "  svd[0].pid =0;\n  svd[0].pidfd =-1;\n")
replace_once("runsv.c", "  svd[1].pid =0;\n  taia_now(&svd[0].start);\n",
             "  svd[1].pid =0;\n  svd[1].pidfd =-1;\n  taia_now(&svd[0].start);\n")
replace_once("runsv.c", "    sig_uncatch(sig_child);\n",
             "    for (int i = 0; i < 2; i++)\n"
             "      if (svd[i].pidfd >= 0) close(svd[i].pidfd);\n"
             "    sig_uncatch(sig_child);\n")
replace_once("runsv.c", "  s->pid =p;\n  pidchanged =1;\n",
             "  if (s->pidfd >= 0) close(s->pidfd);\n"
             "  s->pid =p;\n"
             "  s->pidfd = pidfd_open(p, 0);\n"
             "  pidchanged =1;\n")
replace_once("runsv.c",
             "        svd[0].pid =0;\n        pidchanged =1;\n",
             "        svd[0].pid =0;\n"
             "        if (svd[0].pidfd >= 0) { close(svd[0].pidfd); svd[0].pidfd =-1; }\n"
             "        pidchanged =1;\n")
replace_once("runsv.c",
             "          svd[1].pid =0;\n          pidchanged =1;\n",
             "          svd[1].pid =0;\n"
             "          if (svd[1].pidfd >= 0) { close(svd[1].pidfd); svd[1].pidfd =-1; }\n"
             "          pidchanged =1;\n")

replace_once("Makefile", "./load runit unix.a byte.a -static",
             "./load runit unix.a byte.a")
replace_once("Makefile", "./load runit-init unix.a byte.a -static",
             "./load runit-init unix.a byte.a")
PYEOF

cd "$SRC/src"
timeout 900 make -j6 runit runit-init runsvdir runsv sv chpst runsvchdir svlogd >/dev/null

rm -rf "$STAGE"
mkdir -p "$STAGE/usr/local/bin"
for b in runit runit-init runsvdir runsv sv chpst runsvchdir svlogd; do
    cp "$SRC/src/$b" "$STAGE/usr/local/bin/"
    "$TC/toolchain16/bin/x86_64-nyonos-strip" "$STAGE/usr/local/bin/$b"
done
echo "built runit for nyonOS (stage: $STAGE/usr/local)"
