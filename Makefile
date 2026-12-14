CC = ccache gcc
LD = ld
JOBS ?= $(shell nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)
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
QEMU_CPU = qemu64,+nx,+smep,+smap,+pcid,+rdrand,+rdseed,+fsgsbase,+invpcid
QEMU_SMP ?= 1
QEMU_KVM ?=

QEMU_EXT2 = build/ext2.img
QEMU_FAT ?=
QEMU_FAT_DRIVE = -drive format=raw,file=$(QEMU_FAT)

QEMU = qemu-system-x86_64 -cpu $(QEMU_CPU) \
       -drive format=raw,file=nyonOS.img \
       $(if $(QEMU_FAT),$(QEMU_FAT_DRIVE)) \
       -d int,cpu_reset -D qemu.log -serial stdio -no-reboot -k en-us

EXCLUDE = $(shell find -L src/user -type f 2>/dev/null)

ASM_ABI = obj/syscalls_asm.h
PERCPU_OFF = obj/percpu_off.h

$(ASM_ABI): src/abi/syscalls.def src/abi/abi.h scripts/gen_asm_abi.py
	mkdir -p obj
	python3 scripts/gen_asm_abi.py src/abi/syscalls.def src/abi/abi.h $@

$(PERCPU_OFF): src/arch/x86_64/cpu/cpu.h scripts/gen_percpu_off.py
	mkdir -p obj
	python3 scripts/gen_percpu_off.py src $@

.PHONY: all imageall kernel image run clean run-kvm run-all run-ihatedisplay run-ihatedisplay-kvm fastfetch ports

all: imageall
	qemu-system-x86_64 $(QEMU_KVM) -smp $(QEMU_SMP) -cpu $(QEMU_CPU) -drive format=raw,file=nyonOS.img $(if $(QEMU_FAT),$(QEMU_FAT_DRIVE)) -d int,cpu_reset -D qemu.log -serial stdio -no-reboot -k en-us

ports:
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

imageall: kernel user $(ASM_ABI) $(PERCPU_OFF) ports
	@NANO_BIN=$$(python3 tools/build_nano.py 2>/dev/null); \
	FASTFETCH_BIN=$$($(MAKE) --no-print-directory fastfetch 2>/dev/null); \
	if [ -n "$$NANO_BIN" ]; then \
		NYONOS_NANO="$$NANO_BIN" NYONOS_TERMINFO="build/ports/terminfo" NYONOS_FASTFETCH="$$FASTFETCH_BIN" ./build.sh; \
	else \
		NYONOS_FASTFETCH="$$FASTFETCH_BIN" ./build.sh; \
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

image: kernel user $(ASM_ABI) $(PERCPU_OFF)
	@FASTFETCH_BIN=$$($(MAKE) --no-print-directory fastfetch 2>/dev/null); \
	NYONOS_FASTFETCH="$$FASTFETCH_BIN" ./build.sh

fastfetch:
	@if [ -x tools/build_fastfetch.sh ] && [ ! -f tools/fastfetch.bin ]; then \
		echo "building fastfetch for nyonOS..." >&2; \
		tools/build_fastfetch.sh >/dev/null 2>&1 || true; \
	fi
	@if [ -f tools/fastfetch.bin ]; then echo tools/fastfetch.bin; fi

user:
	$(MAKE) -C src/user NYONOS_MLIBC_CC="$(NYONOS_MLIBC_CC)" NYONOS_MLIBC_LD="$(NYONOS_MLIBC_LD)"

run:
	$(MAKE) clean
	$(MAKE) kernel user $(ASM_ABI) $(PERCPU_OFF)
	./build.sh
	qemu-system-x86_64 $(QEMU_KVM) -smp $(QEMU_SMP) -cpu $(QEMU_CPU) -drive format=raw,file=nyonOS.img $(if $(QEMU_FAT),$(QEMU_FAT_DRIVE)) -d int,cpu_reset -D qemu.log -serial stdio -no-reboot -k en-us

run-kvm:
	$(MAKE) run QEMU_KVM=-enable-kvm

run-all:
	$(MAKE) clean
	$(MAKE) kernel user $(ASM_ABI) $(PERCPU_OFF)
	./build.sh
	qemu-system-x86_64 $(QEMU_KVM) -smp $(QEMU_SMP) -cpu $(QEMU_CPU) -drive format=raw,file=nyonOS.img $(if $(QEMU_FAT),$(QEMU_FAT_DRIVE)) -nic none -device rtl8139,netdev=n1 -netdev user,id=n1 -device AC97 -d int,cpu_reset -D qemu.log -serial stdio -no-reboot -k en-us

run-ihatedisplay: image
	qemu-system-x86_64 $(QEMU_KVM) -smp $(QEMU_SMP) -cpu $(QEMU_CPU) -drive format=raw,file=nyonOS.img $(if $(QEMU_FAT),$(QEMU_FAT_DRIVE)) -d int,cpu_reset -D qemu.log -serial stdio -no-reboot -k en-us -display none

run-ihatedisplay-kvm:
	$(MAKE) run-ihatedisplay QEMU_KVM=-enable-kvm

clean:
	rm -rf bin obj
	$(MAKE) -C src/user clean

.PHONY: all kernel image run run-kvm run-ihatedisplay run-ihatedisplay-kvm clean

-include $(DEP)
