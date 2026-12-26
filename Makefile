CC = ccache gcc
LD = ld
JOBS ?= $(shell nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 6)
ifeq ($(shell test $(JOBS) -gt 6 && echo yes),yes)
JOBS := 6
endif
ifneq ($(findstring j,$(MAKEFLAGS)),)
else
MAKEFLAGS += -j$(JOBS)
endif
CFLAGS = -g -O2 -Wall -Wextra -std=gnu11 -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC -ffunction-sections -fdata-sections -m64 -march=x86-64 -mabi=sysv -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone -mcmodel=kernel -fno-strict-aliasing -fsanitize=undefined -Isrc

TOOLCHAIN_CC_GLOB = $(wildcard ../nyonos-toolchain/toolchain16/bin/x86_64-nyonos-gcc \
                            toolchain/toolchain16/bin/x86_64-nyonos-gcc \
                            ../toolchain/toolchain16/bin/x86_64-nyonos-gcc)
MLIBC_LD_GLOB = $(wildcard ../mlibc/sysdeps/nyonos/nyonos.ld \
                         ../nyonos-mlibc/sysdeps/nyonos/nyonos.ld \
                         mlibc/sysdeps/nyonos/nyonos.ld)

NYONOS_MLIBC_CC ?= $(abspath $(firstword $(TOOLCHAIN_CC_GLOB)))
NYONOS_MLIBC_LD ?= $(abspath $(firstword $(MLIBC_LD_GLOB)))

export NYONOS_MLIBC_CC
export NYONOS_MLIBC_LD

TOOLCHAIN_BIN = $(patsubst %/,%,$(dir $(NYONOS_MLIBC_CC)))
export PATH := $(TOOLCHAIN_BIN):$(PATH)
LDFLAGS = -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -z noexecstack -T linker.ld -no-pie --gc-sections

SRCFILES = $(filter-out $(EXCLUDE),$(shell find -L src -type f 2>/dev/null | LC_ALL=C sort))
CFILES = $(filter %.c,$(SRCFILES))
SFILES = $(filter %.s,$(SRCFILES))
SFILES_S = $(filter %.S,$(SRCFILES))
OBJ = $(addprefix obj/,$(CFILES:.c=.c.o) $(SFILES:.s=.s.o) $(SFILES_S:.S=.S.o))
DEP = $(OBJ:.o=.d)
DEPFLAGS = -MMD -MP
OUTPUT := nyonOS

# ---- user configuration (override on the command line) ----
# make build                         # disk only, no QEMU
# make run                           # build + boot (foreground)
# make run KVM=1 SMP=2 RAM=2048      # examples
# make run PORTS="runit busybox bash gcc"
# make run-test                      # headless boot-suite check
PORTS     ?= runit busybox bash
BOOT_TESTS ?= 0

SMP       ?= 4
RAM       ?= 1024
KVM       ?= 0
NET       ?= user
HOSTFWD   ?= 2223-:2222
TAP_IF    ?= tap0
AUDIO     ?= 1
DISPLAY   ?= auto
SERIAL    ?= stdio
CPU       ?= qemu64,+nx,+smep,+smap,+pcid,+rdrand,+rdseed,+fsgsbase,+invpcid
TEST_TIMEOUT ?= 50

QEMU_KVM_FLAG :=
ifeq ($(KVM),1)
QEMU_KVM_FLAG := -enable-kvm
endif

QEMU_NET :=
ifeq ($(NET),user)
ifneq ($(HOSTFWD),)
QEMU_NET := -nic none -device rtl8139,netdev=n1 -netdev user,id=n1,hostfwd=tcp::$(HOSTFWD)
else
QEMU_NET := -nic none -device rtl8139,netdev=n1 -netdev user,id=n1
endif
else ifeq ($(NET),tap)
QEMU_NET := -nic none -device rtl8139,netdev=n1 -netdev tap,id=n1,ifname=$(TAP_IF),script=no,downscript=no
else ifneq ($(NET),none)
$(error NET must be user, tap or none (got "$(NET)"))
endif

QEMU_AUDIO :=
ifeq ($(AUDIO),1)
QEMU_AUDIO := -device AC97
endif

QEMU_DISPLAY :=
ifeq ($(DISPLAY),none)
QEMU_DISPLAY := -display none
endif

QEMU_SERIAL :=
ifeq ($(SERIAL),stdio)
QEMU_SERIAL := -serial stdio
else ifeq ($(SERIAL),none)
QEMU_SERIAL := -serial none
else
QEMU_SERIAL := -serial $(SERIAL)
endif

QEMU_FAT ?=
QEMU_FAT_DRIVE = -drive format=raw,file=$(QEMU_FAT)

QEMU = qemu-system-x86_64 $(QEMU_KVM_FLAG) -smp $(SMP) -m $(RAM) -cpu $(CPU) \
       -drive format=raw,file=nyonOS.img \
       $(if $(QEMU_FAT),$(QEMU_FAT_DRIVE)) \
       $(QEMU_NET) $(QEMU_AUDIO) $(QEMU_DISPLAY) $(QEMU_SERIAL) \
       -no-reboot -k en-us

EXCLUDE = $(shell find -L src/user -type f 2>/dev/null)

ASM_ABI = obj/syscalls_asm.h
PERCPU_OFF = obj/percpu_off.h

$(ASM_ABI): src/abi/syscalls.def src/abi/abi.h scripts/gen_asm_abi.py
	mkdir -p obj
	python3 scripts/gen_asm_abi.py src/abi/syscalls.def src/abi/abi.h $@

$(PERCPU_OFF): src/arch/x86_64/cpu/cpu.h scripts/gen_percpu_off.py
	mkdir -p obj
	python3 scripts/gen_percpu_off.py src $@

.PHONY: all build help kernel image run run-kvm clean fastfetch ports-deps

all: build

help:
	@echo "targets:"
	@echo "  make build        build kernel+userland+nyonOS.img (no tests)"
	@echo "  make run          build, then boot QEMU in the foreground"
	@echo "  make run-test     headless boot-suite verdict (<=50s)"
	@echo "  make run-test-kvm same with KVM (<=50s)"
	@echo "  make clean        remove build outputs"
	@echo ""
	@echo "variables (make <target> VAR=value):"
	@echo "  PORTS=$(PORTS)"
	@echo "    space-separated staged ports; PORTS=all stages everything present"
	@echo "    known: runit busybox bash gcc cpython openssh links xbps nano lua sdl tinygl butterscotch"
	@echo "           micropython fastfetch dropbear sdl tcc bc zlib terminfo"
	@echo "  SMP=$(SMP) RAM=$(RAM) KVM=$(KVM) NET=$(NET) AUDIO=$(AUDIO)"
	@echo "  DISPLAY=$(DISPLAY) SERIAL=$(SERIAL) HOSTFWD=$(HOSTFWD) TAP_IF=$(TAP_IF)"
	@echo "  CPU=$(CPU)"
	@echo "  JOBS=$(JOBS) BOOT_TESTS=$(BOOT_TESTS) TEST_TIMEOUT=$(TEST_TIMEOUT)"

ports-deps:
	@python3 tools/build_nano.py > /dev/null 2>&1 || true
	@$(MAKE) --no-print-directory fastfetch > /dev/null 2>&1 || true
	@bash tools/build_lua.sh > /dev/null 2>&1 || true
	@bash tools/build_tcc.sh > /dev/null 2>&1 || true
	@bash tools/build_binutils.sh > /dev/null 2>&1 || true
	@bash tools/build_gnumake.sh > /dev/null 2>&1 || true
	@bash tools/build_micropython.sh > /dev/null 2>&1 || true
	@bash tools/build_miniaudio.sh > /dev/null 2>&1 || true
	@bash tools/build_zlib.sh > /dev/null 2>&1 || true
	@bash tools/build_bc.sh > /dev/null 2>&1 || true
	@bash tools/build_sdl2.sh > /dev/null 2>&1 || true
	@bash tools/build_tinygl.sh > /dev/null 2>&1 || true
	@bash tools/build_butterscotch.sh > /dev/null 2>&1 || true

build: kernel user $(ASM_ABI) $(PERCPU_OFF)
	@NANO_BIN=$$(python3 tools/build_nano.py 2>/dev/null); \
	FASTFETCH_BIN=$$($(MAKE) --no-print-directory fastfetch 2>/dev/null); \
	if [ -n "$$NANO_BIN" ]; then \
		NYONOS_PORTS="$(PORTS)" BOOT_TESTS="$(BOOT_TESTS)" NYONOS_NANO="$$NANO_BIN" NYONOS_TERMINFO="build/ports/terminfo" NYONOS_FASTFETCH="$$FASTFETCH_BIN" ./build.sh; \
	else \
		NYONOS_PORTS="$(PORTS)" BOOT_TESTS="$(BOOT_TESTS)" NYONOS_FASTFETCH="$$FASTFETCH_BIN" ./build.sh; \
	fi

kernel: bin/$(OUTPUT)

bin/$(OUTPUT): $(OBJ) linker.ld
	mkdir -p "$(dir $@)"
	$(LD) $(LDFLAGS) $(OBJ) -o $@

obj/%.c.o: %.c
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

obj/src/kernel/debug/ubsan.c.o: CFLAGS := $(filter-out -fsanitize=undefined,$(CFLAGS))

obj/src/lwip/%.c.o: CFLAGS := $(filter-out -fsanitize=undefined,$(CFLAGS))
obj/src/lwip/%.c.o: CFLAGS += -Isrc/lwip/include -Isrc/kernel/net/lwip
obj/src/kernel/net/net.c.o: CFLAGS += -Isrc/lwip/include -Isrc/kernel/net/lwip
obj/src/kernel/net/socket.c.o: CFLAGS += -Isrc/lwip/include -Isrc/kernel/net/lwip

obj/%.s.o: %.s $(ASM_ABI) $(PERCPU_OFF)
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) -x assembler-with-cpp -Iobj -c $< -o $@

obj/%.S.o: %.S
	mkdir -p "$(dir $@)"
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

# Back-compat alias for old scripts.
image: build

fastfetch:
	@if [ -x tools/build_fastfetch.sh ] && [ ! -f tools/fastfetch.bin ]; then \
		echo "building fastfetch for nyonOS..." >&2; \
		tools/build_fastfetch.sh >/dev/null 2>&1 || true; \
	fi
	@if [ -f tools/fastfetch.bin ]; then echo tools/fastfetch.bin; fi

user:
	$(MAKE) -C src/user NYONOS_MLIBC_CC="$(NYONOS_MLIBC_CC)" NYONOS_MLIBC_LD="$(NYONOS_MLIBC_LD)"

run: build
	$(QEMU)

run-kvm:
	$(MAKE) run KVM=1

TEST_LOG = build/test.log

run-test:
	$(MAKE) --no-print-directory build BOOT_TESTS=1 PORTS="runit busybox bash gcc cpython openssh links xbps dropbear nano"
	rm -f $(TEST_LOG)
	timeout $(TEST_TIMEOUT) qemu-system-x86_64 $(QEMU_KVM_FLAG) -smp $(SMP) -m $(RAM) -cpu $(CPU) -drive format=raw,file=nyonOS.img -serial file:$(TEST_LOG) -no-reboot -k en-us -display none -nic none -device rtl8139,netdev=n1 -netdev user,id=n1 & \
	qpid=$$!; \
	elapsed=0; \
	while [ $$elapsed -lt $(TEST_TIMEOUT) ]; do \
		if grep -aq '^login: ' $(TEST_LOG) 2>/dev/null; then break; fi; \
		if ! kill -0 $$qpid 2>/dev/null; then break; fi; \
		sleep 1; elapsed=$$((elapsed + 1)); \
	done; \
	kill $$qpid 2>/dev/null; \
	wait $$qpid 2>/dev/null; \
	fails=$$(grep -ac FAIL $(TEST_LOG) 2>/dev/null || true); \
	panics=$$(grep -ac 'PANIC\|panic:' $(TEST_LOG) 2>/dev/null || true); \
	if grep -aq '^login: ' $(TEST_LOG) && [ "$$fails" = "0" ] && [ "$$panics" = "0" ]; then \
		echo "TEST PASSED in $${elapsed}s (log: $(TEST_LOG))"; \
	else \
		echo "TEST FAILED after $${elapsed}s (fails=$$fails panics=$$panics, log: $(TEST_LOG))"; \
		grep -aE 'FAIL|PANIC|panic:' $(TEST_LOG) | head -20; \
		exit 1; \
	fi

run-test-kvm:
	$(MAKE) run-test KVM=1

clean:
	rm -rf bin obj
	$(MAKE) -C src/user clean

.PHONY: all kernel image run run-kvm run-ihatedisplay run-ihatedisplay-kvm run-test run-test-kvm clean

-include $(DEP)
