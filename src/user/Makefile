TC_ROOT ?= $(abspath $(CURDIR)/../../../nyonos-toolchain)

MLIBC_CC = $(NYONOS_MLIBC_CC)
MLIBC_LD = $(NYONOS_MLIBC_LD)
MLIBC_LIBC ?= $(TC_ROOT)/sysroot/usr/lib/libc.a
MLIBC_BIN_DIR = $(patsubst %/,%,$(dir $(MLIBC_CC)))
MLIBC_LD_LINK = obj/ldlink/ld
MLIBC_CC_RUN = $(MLIBC_CC) -B$(abspath $(MLIBC_LD_LINK))

DYN_SYSROOT ?= $(TC_ROOT)/sysroot
DYN_FLAGS = --sysroot=$(DYN_SYSROOT) -Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib -L$(DYN_SYSROOT)/usr/local/lib

.DEFAULT_GOAL := all

USER_STRING = string.o
USER_CC = gcc
USER_CFLAGS = -Wall -Wextra -std=gnu11 -ffreestanding -fno-stack-protector -fno-stack-check \
              -fno-builtin -fPIE -m64 -mno-red-zone -mcmodel=small \
              -fomit-frame-pointer -fno-asynchronous-unwind-tables -fno-unwind-tables -I. -I$(CURDIR)/../abi
USER_LDFLAGS = -nostdlib -static-pie -pie -z noexecstack -T user.ld

BINS = bin/hello bin/fdtest bin/mmtest bin/forktest bin/pipetest bin/fstest bin/fd2test bin/evtest bin/fbtest bin/devtest

ifneq ($(NYONOS_MLIBC_CC),)
BINS += bin/thrkill bin/sdldemo bin/sdlcube bin/screentest2 bin/screentest bin/gfxtest bin/sdltest bin/bc bin/ztest bin/audiotest bin/cpptest bin/chmodtest bin/who bin/dsotest bin/shmtest bin/nstest bin/tlstest2 bin/demandtest bin/init bin/login bin/permtest bin/dltest bin/dynhello libtest.so bin/mmaptest bin/procfstest bin/mhello bin/sdtest bin/thrtest bin/clktest bin/proctest bin/exectest bin/fdprobe bin/sigtest bin/systest bin/asynctest bin/tlstest bin/tcptest bin/sshtest bin/ptytest bin/gcctest bin/nanotest bin/pythontest bin/osstest bin/fifotest bin/runittest bin/cttytest bin/linkstest bin/reboot bin/poweroff bin/halt bin/shutdown bin/svlogtest bin/logdaemon bin/xbpstest bin/tmpfstest bin/inotifytest bin/pidfdtest bin/tinygltest bin/tinygldemo
endif

-include $(BINS:=.o)

all: $(BINS)

$(MLIBC_LD_LINK):
	mkdir -p $(dir $@)
	ln -sf $(MLIBC_BIN_DIR)/x86_64-nyonos-ld $@

string.o: string.c
	$(USER_CC) $(USER_CFLAGS) -c $< -o $@

bin/%: %.o crt0.o user.ld $(USER_STRING)
	mkdir -p "$(dir $@)"
	$(USER_CC) $(USER_LDFLAGS) $(USER_STRING) $(filter-out $(USER_STRING),$(filter %.o $%,$^)) -o $@

bin/mhello: mlibc_hello.c $(MLIBC_LD) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/fdprobe: fdprobe.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/tcptest: tcptest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/sshtest: sshtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/ptytest: ptytest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/gcctest: gcctest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/nanotest: nanotest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/pythontest: pythontest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/osstest: osstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc -lcrypt

bin/fifotest: fifotest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/runittest: runittest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/cttytest: cttytest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/linkstest: linkstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/reboot bin/poweroff bin/halt bin/shutdown: powerctl.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/svlogtest: svlogtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/logdaemon: logdaemon.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/xbpstest: xbpstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/tmpfstest: tmpfstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/inotifytest: inotifytest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/dltest: dltest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -I$(CURDIR)/../abi -s $< -o $@ -lc

bin/audiotest: audiotest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/screentest2: screentest2.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/screentest: screentest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/gfxtest: gfxtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

NYONOS_CC_ALL = $(TC_ROOT)/toolchain-all/bin/x86_64-nyonos-gcc

bin/thrkill: thrkill.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/sdldemo: sdldemo.c $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(NYONOS_CC_ALL) --sysroot=$(DYN_SYSROOT) -O2 -L$(DYN_SYSROOT)/usr/local/lib $< -o $@ -lSDL2 -lc -lm \
		-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib

bin/sdlcube: sdlcube.c $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(NYONOS_CC_ALL) --sysroot=$(DYN_SYSROOT) -O2 -L$(DYN_SYSROOT)/usr/local/lib $< -o $@ -lSDL2 -lc -lm \
		-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib

bin/sdltest: sdltest.c $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(NYONOS_CC_ALL) --sysroot=$(DYN_SYSROOT) -O2 -L$(DYN_SYSROOT)/usr/local/lib $< -o $@ -lSDL2 -lc \
		-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib

bin/bc: $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	timeout 240 bash $(CURDIR)/../../tools/build_bc.sh > /dev/null 2>&1

bin/ztest: ztest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	bash $(CURDIR)/../../tools/build_zlib.sh > /dev/null 2>&1

bin/tinygltest: tinygltest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	bash $(CURDIR)/../../tools/build_tinygl.sh > /dev/null 2>&1

bin/tinygldemo: tinygldemo.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	bash $(CURDIR)/../../tools/build_tinygl.sh > /dev/null 2>&1

bin/pidfdtest: pidfdtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

NYONOS_CXX = $(TC_ROOT)/toolchain-all/bin/x86_64-nyonos-g++
NYONOS_CXX_STRIP = $(MLIBC_BIN_DIR)/x86_64-nyonos-strip

bin/cpptest: cpptest.cpp $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(NYONOS_CXX) --sysroot=$(DYN_SYSROOT) -O2 -L$(DYN_SYSROOT)/usr/local/lib $< -o $@ \
		-Wl,-dynamic-linker,/usr/lib/ld.so -Wl,-rpath,/usr/lib
	$(NYONOS_CXX_STRIP) $@ -o $@.stripped && mv $@.stripped $@

bin/chmodtest: chmodtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/who: who.c utmp.h $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/dsotest: dsotest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/shmtest: shmtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/nstest: nstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/tlstest2: tlstest2.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/demandtest: demandtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/init: init.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/login: login.c utmp.h $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/permtest: permtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/dynhello: dynhello.c $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

libtest.so: libtest.c
	$(MLIBC_CC_RUN) -shared -fPIC -nostdlib -Wl,--hash-style=gnu $< -o $@

bin/mmaptest: mmaptest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -I$(CURDIR)/../abi -s $< -o $@ -lc

bin/procfstest: procfstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -I$(CURDIR)/../abi -s $< -o $@ -lc

bin/sdtest: sdtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/thrtest: thrtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/clktest: clktest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/proctest: proctest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/sigtest: sigtest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -I$(CURDIR)/../abi -s $< -o $@ -lc

bin/systest: systest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -I$(CURDIR)/../abi -s $< -o $@ -lc

bin/asynctest: asynctest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -I$(CURDIR)/../abi -s $< -o $@ -lc

bin/exectest: exectest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

bin/tlstest: tlstest.c $(MLIBC_LD) $(MLIBC_LIBC) $(MLIBC_LD_LINK)
	mkdir -p "$(dir $@)"
	$(MLIBC_CC_RUN) $(DYN_FLAGS) -s $< -o $@ -lc

%.o: %.c
	mkdir -p "$(dir $@)"
	$(USER_CC) $(USER_CFLAGS) -MMD -MP -c $< -o $@

crt0.o: crt0.S
	mkdir -p "$(dir $@)"
	$(USER_CC) $(USER_CFLAGS) -c $< -o $@

clean:
	rm -rf bin *.o *.d

.PHONY: all clean


