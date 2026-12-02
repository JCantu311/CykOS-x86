# CykOS Parallel Makefile (equivalent to make.sh, safe for make -j)

SHELL := /bin/bash

HOST_ARCH := $(shell uname -m)

# 1. Detect Cross-Compiler with ARM host protection
CC := $(shell \
	if command -v i686-elf-gcc >/dev/null 2>&1; then echo i686-elf-gcc; \
	elif command -v x86_64-linux-gnu-gcc >/dev/null 2>&1; then echo x86_64-linux-gnu-gcc; \
	elif command -v x86_64-elf-gcc >/dev/null 2>&1; then echo x86_64-elf-gcc; \
	elif command -v gcc >/dev/null 2>&1; then echo gcc; \
	fi)

ifeq ($(CC),)
$(error No suitable C compiler found)
endif
ifeq ($(CC),gcc)
ifneq ($(filter aarch64 arm64 armv7l,$(HOST_ARCH)),)
$(error Native 'gcc' on this machine outputs ARM code! Please install an x86 cross-compiler)
endif
endif

# 2. Detect Linker
RUSTC_SYSROOT := $(shell rustc --print sysroot 2>/dev/null)
RUSTC_HOST := $(shell rustc -vV 2>/dev/null | sed -n 's/^host: //p')
RUSTC_LLD := $(RUSTC_SYSROOT)/lib/rustlib/$(RUSTC_HOST)/bin/gcc-ld/ld.lld

LD := $(shell \
	if command -v i686-elf-ld >/dev/null 2>&1; then echo i686-elf-ld; \
	elif command -v ld.lld >/dev/null 2>&1; then echo ld.lld; \
	elif command -v x86_64-linux-gnu-ld >/dev/null 2>&1; then echo x86_64-linux-gnu-ld; \
	elif [ -x "$(RUSTC_LLD)" ]; then echo "$(RUSTC_LLD)"; \
	elif command -v x86_64-elf-ld >/dev/null 2>&1; then echo x86_64-elf-ld; \
	elif command -v ld >/dev/null 2>&1; then echo ld; \
	fi)

ifeq ($(LD),)
$(error No linker found)
endif

# 3. Detect Archiver
AR := $(shell \
	if command -v i686-elf-ar >/dev/null 2>&1; then echo i686-elf-ar; \
	elif command -v x86_64-linux-gnu-ar >/dev/null 2>&1; then echo x86_64-linux-gnu-ar; \
	elif command -v llvm-ar >/dev/null 2>&1; then echo llvm-ar; \
	else echo ar; \
	fi)

HAS_RUSTC := $(shell command -v rustc >/dev/null 2>&1 && echo 1)
ifneq ($(HAS_RUSTC),1)
$(error rustc not found! Please install Rust to build CykShell and userland apps)
endif

HAS_GRUB_FILE := $(shell command -v grub-file >/dev/null 2>&1 && echo 1)
HAS_GRUB_MKSTANDALONE := $(shell command -v grub-mkstandalone >/dev/null 2>&1 && echo 1)
HAS_VBOXMANAGE := $(shell command -v VBoxManage >/dev/null 2>&1 && echo 1)
HAS_QEMU_IMG := $(shell command -v qemu-img >/dev/null 2>&1 && echo 1)
HAS_XORRISO := $(shell command -v xorriso >/dev/null 2>&1 && echo 1)

# Kernel and driver code must not use SSE/MMX: the kernel never saves or
# restores that state, and auto-vectorised loops fault on unaligned stacks.
KERNEL_NOSIMD := -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-avx

COMMON_CFLAGS := -m32 -ffreestanding -O2 -nostdlib -fno-pic -fno-pie $(KERNEL_NOSIMD) \
	-fno-delete-null-pointer-checks --param=min-pagesize=0 \
	-ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables \
	-fno-builtin -fno-stack-protector -Wall -Wextra \
	-Isrc/kernel -Isrc/storage -Isrc/drivers

DRIVER_CFLAGS := -m32 -DMODULE_LOAD_ADDRESS=0 -ffreestanding -O2 -nostdlib -fPIC $(KERNEL_NOSIMD) \
	-fno-asynchronous-unwind-tables -fno-builtin -fno-stack-protector \
	-Wall -Wextra -Isrc/kernel -Isrc/storage -Isrc/drivers

# The shell is linked into the kernel, so like other kernel code it must not
# use SSE (the kernel does not save SSE state). The i586 target has no SSE in
# either the shell or Rust's prebuilt core library. User programs keep the
# i686/SSE2 baseline, which boot.s enforces with a CPUID check.
SHELL_RUST_TARGET := i586-unknown-linux-gnu

RUST_FLAGS := --target i686-unknown-linux-gnu -O -C debuginfo=0 \
	-C overflow-checks=no -C relocation-model=pic -C panic=abort

LIBC_CFLAGS := -m32 -ffreestanding -O2 -nostdlib -fPIC \
	-ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables \
	-fno-builtin -fno-stack-protector -Wall -Wextra -Ilibc/include

LUA_CFLAGS := -m32 -ffreestanding -O2 -nostdlib -fPIC \
	-ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables \
	-fno-builtin -fno-stack-protector -Wall -Wextra \
	-Iports/lua/include -Ilibc/include -Ithird_party/lua \
	-include ports/lua/cykos_compat.h -DLUA_CYKOS \
	-Dluai_makeseed=cykos_lua_makeseed -Dl_strcoll=strcmp

# Kernel & storage objects
KERNEL_SRCS := $(wildcard src/kernel/*.c src/storage/*.c)
KERNEL_OBJS := $(patsubst %.c,bin/%.o,$(notdir $(KERNEL_SRCS)))
KERNEL_LINK_OBJS := bin/boot.o bin/cykastd.o bin/ata.o bin/ahci.o bin/nvme.o \
	bin/fat16.o bin/fat32.o bin/ext2.o bin/vfs.o bin/modload.o bin/usercmd.o \
	bin/idt.o bin/syscall.o bin/permissions.o bin/accounts.o bin/heap.o \
	bin/paging.o bin/gdt.o bin/exports.o bin/pci.o bin/sched.o bin/net.o bin/netsock.o \
	bin/rtc.o bin/random.o bin/kernel.o

# Drivers from DRIVERS.LST (or defaults)
ifneq ($(wildcard DRIVERS.LST),)
DRIVER_PAIRS := $(shell awk '!/^[[:space:]]*(#|$$)/ { print $$1 ":" $$2 }' DRIVERS.LST)
DRIVER_BINS := $(foreach p,$(DRIVER_PAIRS),$(word 2,$(subst :, ,$(p))))
else
DRIVER_BINS := bin/cykeybrd.drv bin/cysound.drv bin/cypcspk.drv bin/cyhda.drv bin/cykdisk.drv bin/cydisplay.drv bin/cykusb.drv
endif

# Rust userland apps
RUST_APP_SRCS := $(filter-out apps/cykos.rs,$(shell find apps -type f -name '*.rs' | sort))
RUST_APP_BINS := $(foreach s,$(RUST_APP_SRCS),bin/$(shell basename $(s) .rs | tr '[:lower:]' '[:upper:]').BIN)
ifneq ($(wildcard src/user/edit.rs),)
RUST_APP_BINS += bin/EDIT.BIN
endif

# POSIX libc & C userland apps
LIBC_CSRCS := $(wildcard libc/src/*.c)
LIBC_COBJS := $(patsubst libc/src/%.c,bin/libc_objs/%.o,$(LIBC_CSRCS))
ifneq ($(wildcard libc/src/setjmp.S),)
LIBC_SOBJS := bin/libc_objs/setjmp.o
endif
LIBC_OBJS := $(LIBC_COBJS) $(LIBC_SOBJS)

C_APP_SRCS := $(wildcard apps/*.c)
C_APP_BINS := $(foreach s,$(C_APP_SRCS),bin/$(shell basename $(s) .c | tr '[:lower:]' '[:upper:]').BIN)

# Shared libraries (.so)
SO_SRCS := $(wildcard libs/*.c)
SO_BINS := $(foreach s,$(SO_SRCS),bin/LIB$(shell basename $(s) .c | tr '[:lower:]' '[:upper:]').SO)

# Lua objects
LUA_CORES := lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject \
	lopcodes lparser lstate lstring ltable ltm lundump lvm lzio lauxlib \
	lbaselib lcorolib lstrlib ltablib lutf8lib
LUA_OBJS := $(addprefix bin/lua_objs/,$(addsuffix .o,$(LUA_CORES))) \
	bin/lua_objs/cykos_compat.o bin/lua_objs/main.o

DOOM_DIR := third_party/doomgeneric/doomgeneric
DOOM_OUTPUT := ../../../bin/DOOM.BIN

# Optional outputs
BOOTX64_TARGET := $(if $(HAS_GRUB_MKSTANDALONE),bin/BOOTX64.EFI,)
VDI_TARGET := $(if $(or $(HAS_VBOXMANAGE),$(HAS_QEMU_IMG)),bin/images/cykos.vdi,)
VMDK_TARGET := $(if $(or $(HAS_VBOXMANAGE),$(HAS_QEMU_IMG)),bin/images/cykos.vmdk,)
VHD_TARGET := $(if $(or $(HAS_VBOXMANAGE),$(HAS_QEMU_IMG)),bin/images/cykos.vhd,)
ISO_TARGET := $(if $(HAS_XORRISO),bin/images/cykos-installer.iso,)

ALL_IMAGE_DEPS := \
	bin/mbr.bin bin/stage2.bin bin/KERNEL.BIN bin/KERNEL.ELF $(BOOTX64_TARGET) \
	bin/SHELL.BIN $(DRIVER_BINS) $(SO_BINS) bin/MODULES.CFG \
	$(RUST_APP_BINS) $(C_APP_BINS) bin/LUA.BIN bin/DOOM.BIN bin/DOOM1.WAD bin/GENERALUSER-GS.SF2 \
	bin/LINKS.BIN bin/TLSTEST.BIN

.PHONY: all clean rebuild toolchain

all: bin/images/cykos.img $(VDI_TARGET) $(VMDK_TARGET) $(VHD_TARGET) $(ISO_TARGET)
	@echo "----------------------------------------"
	@echo "Build successful! Disk images and, when available, cykos-installer.iso are in bin/images."

toolchain: bin/libc.a bin/libc_objs/crt0.o toolchain/build-binutils-gcc.sh \
	toolchain/build-gcc-sysroot.sh toolchain/i686-cykos-gcc toolchain/cykos-high.ld
	bash toolchain/build-binutils-gcc.sh

clean:
	@echo "Cleaning stale build artifacts..."
	@rm -rf bin
	@if [ -d "$(DOOM_DIR)/build" ]; then rm -rf "$(DOOM_DIR)/build"; fi

rebuild:
	@$(MAKE) clean
	@$(MAKE) all

bin/.dirs-ready:
	@mkdir -p bin bin/libc_objs bin/lua_objs bin/images
	@touch $@

bin/.rust-target-ready: | bin/.dirs-ready
	@if command -v rustup >/dev/null 2>&1; then \
		rustup target add i686-unknown-linux-gnu i586-unknown-linux-gnu 2>/dev/null || true; \
	fi
	@touch $@

# Boot assembly targets
bin/boot.o: src/boot/boot.s | bin/.dirs-ready
	nasm -f elf32 $< -o $@

bin/uefi_entry.o: src/boot/uefi_entry.asm | bin/.dirs-ready
	nasm -f elf32 $< -o $@

bin/mbr.bin: src/boot/mbr.asm | bin/.dirs-ready
	nasm -f bin $< -o $@

bin/stage2.bin: src/boot/stage2.asm | bin/.dirs-ready
	nasm -f bin $< -o $@

# Level 1 Kernel & Storage C objects (compiled in parallel)
bin/%.o: src/kernel/%.c | bin/.dirs-ready
	"$(CC)" $(COMMON_CFLAGS) -c $< -o $@

bin/%.o: src/storage/%.c | bin/.dirs-ready
	"$(CC)" $(COMMON_CFLAGS) -c $< -o $@

# Level 3 CykShell (Rust)
bin/libshell.a: src/user/shell.rs src/user/terminal.rs bin/.rust-target-ready
	@echo "Compiling Level 3 CykShell (Rust)..."
	@rustc --target $(SHELL_RUST_TARGET) -O -C overflow-checks=no -C relocation-model=static -C panic=abort --crate-type=staticlib $< -o $@

# Link Level 1 Kernel (BIOS flat binary) and UEFI ELF32 Multiboot2 kernel
bin/KERNEL.BIN: $(KERNEL_LINK_OBJS) bin/libshell.a config/linker.ld
	"$(LD)" -m elf_i386 -T config/linker.ld --gc-sections --no-dynamic-linker -no-pie \
		-Map bin/kernel.map $(KERNEL_LINK_OBJS) bin/libshell.a -o $@

bin/kernel.map: bin/KERNEL.BIN
	@true

bin/KERNEL.ELF: bin/uefi_entry.o $(KERNEL_LINK_OBJS) bin/libshell.a config/uefi-linker.ld
	"$(LD)" -m elf_i386 -T config/uefi-linker.ld --gc-sections --no-dynamic-linker -no-pie \
		-Map bin/kernel-uefi.map bin/uefi_entry.o $(KERNEL_LINK_OBJS) bin/libshell.a -o $@
	@if [ "$(HAS_GRUB_FILE)" = "1" ]; then grub-file --is-x86-multiboot2 $@; fi

ifeq ($(HAS_GRUB_MKSTANDALONE),1)
bin/BOOTX64.EFI: tools/grub-uefi.cfg | bin/.dirs-ready
	grub-mkstandalone --format=x86_64-efi --output=$@ \
		--compress=xz --locales='' --fonts='' --themes='' \
		--install-modules="part_msdos fat multiboot2 normal terminal efi_gop video video_fb gfxterm font" \
		--modules="part_msdos fat multiboot2 normal terminal efi_gop video video_fb gfxterm font" \
		"boot/grub/grub.cfg=tools/grub-uefi.cfg"
endif

# Export Kernel Symbols
bin/kernel_syms.ld: bin/kernel.map
	@printf '%s\n' \
		"import re" \
		"symbols = {}" \
		"with open('bin/kernel.map') as f:" \
		"    for line in f:" \
		"        line = line.strip()" \
		"        if not line: continue" \
		"        m = re.search(r'\\b0x([0-9a-fA-F]{4,16})\\s+([a-zA-Z_][a-zA-Z0-9_]*)\\b', line)" \
		"        if m:" \
		"            val = int(m.group(1), 16); name = m.group(2)" \
		"            if 0x10000 <= val < 0x90000 and name not in symbols: symbols[name] = f'0x{val:08x}'" \
		"            continue" \
		"        parts = line.split()" \
		"        if len(parts) >= 2 and re.match(r'^[0-9a-fA-F]{4,16}$$', parts[0]) and re.match(r'^[a-zA-Z_][a-zA-Z0-9_]*$$', parts[-1]):" \
		"            val = int(parts[0], 16); name = parts[-1]" \
		"            if 0x10000 <= val < 0x90000 and name not in symbols: symbols[name] = f'0x{val:08x}'" \
		"with open('$@', 'w') as out:" \
		"    for sym, addr in sorted(symbols.items()): out.write(f'{sym} = {addr};\\n')" \
		"key_syms = [s for s in ['print_string', 'print_char', 'fat16_read_file_by_name', 'fat16_write_file'] if s in symbols]" \
		"print(f'  -> Exported {len(symbols)} kernel symbols. Key symbols found: {\", \".join(key_syms)}')" \
		| python3 -

# Standalone Level 3 Shell
bin/SHELL.BIN: bin/kernel_syms.ld bin/libshell.a src/user/shell.ld
	@python3 -c "with open('bin/kernel_syms.ld') as s, open('bin/kernel_syms_shell.ld', 'w') as t: t.writelines(l for l in s if not l.startswith('shell_main = '))"
	"$(LD)" -m elf_i386 -T src/user/shell.ld --gc-sections -u main bin/kernel_syms_shell.ld bin/libshell.a -o $@
	@rm -f bin/kernel_syms_shell.ld

# Level 2 Standalone Drivers (compiled in parallel)
define DRIVER_RULE
$(word 2,$(subst :, ,$(1))): $(word 1,$(subst :, ,$(1))) Makefile DRIVERS.LST src/kernel/module.h src/kernel/modload.h | bin/.dirs-ready
	@mkdir -p "$$(dir $$@)"
	@echo "Building relocatable driver: $$< -> $$@"
	@"$(CC)" $(DRIVER_CFLAGS) -c "$$<" -o "$$@.o"
	@"$(LD)" -m elf_i386 -shared -Bsymbolic --hash-style=sysv --gc-sections -e 0 "$$@.o" -o "$$@"
	@rm -f "$$@.o"
endef
$(foreach p,$(DRIVER_PAIRS),$(eval $(call DRIVER_RULE,$(p))))

# MODULES.CFG from DRIVERS.LST
bin/MODULES.CFG: DRIVERS.LST | bin/.dirs-ready
	@echo "Building MODULES.CFG from DRIVERS.LST manifest..."
	@printf "# CykOS Boot-Time Kernel Module List\n" > $@
	@while IFS= read -r line || [[ -n "$$line" ]]; do \
		[ -z "$$line" ] && continue; \
		echo "$$line" | grep -q '^#' && continue; \
		driver_file=$$(echo "$$line" | awk '{print $$2}'); \
		[ -z "$$driver_file" ] && continue; \
		[ "$$(echo "$$line" | awk '{print $$3}')" = "ondemand" ] && continue; \
		driver_filename="$${driver_file##*/}"; \
		driver_stem_upper=$$(echo "$${driver_filename%.*}" | tr '[:lower:]' '[:upper:]'); \
		driver_ext_upper=$$(echo "$${driver_filename##*.}" | tr '[:lower:]' '[:upper:]'); \
		driver_file_upper="$${driver_stem_upper:0:8}.$${driver_ext_upper}"; \
		printf "/BOOT/DRIVERS/%s\n" "$$driver_file_upper" >> $@; \
	done < DRIVERS.LST

# Level 4 Rust Userland Applications (compiled in parallel)
define RUST_APP_RULE
$(1): $(2) bin/.rust-target-ready src/user/static_elf.ld
	@mode="$$$${CYKOS_LINK_MODE:-}"; \
	if [ -z "$$$$mode" ] && [ -f APP_LINKING.LST ]; then \
		mode=$$$$(awk -v app="$(3)" 'toupper($$$$1) == app { print tolower($$$$2); exit }' APP_LINKING.LST); \
	fi; \
	mode="$$$${mode:-static}"; \
	echo "  Compiling Rust App: $(2) -> $(1) ($$$$mode)"; \
	rm -f "$(1)" "$(1).a" "$(1).o"; \
	if rustc $(RUST_FLAGS) --emit=obj "$(2)" -o "$(1).o" 2>/dev/null; then \
		if [ "$$$$mode" = "static" ]; then \
			"$(LD)" -m elf_i386 -T src/user/static_elf.ld --gc-sections --no-dynamic-linker -s -u main "$(1).o" -o "$(1)" 2>/dev/null || rm -f "$(1)"; \
		else \
			"$(LD)" -m elf_i386 -shared -Bsymbolic --hash-style=sysv --gc-sections -e main -s "$(1).o" -o "$(1)" 2>/dev/null || rm -f "$(1)"; \
		fi; \
		rm -f "$(1).o"; \
	fi; \
	if [ ! -f "$(1)" ]; then \
		rustc $(RUST_FLAGS) --crate-type=staticlib "$(2)" -o "$(1).a"; \
		if [ "$$$$mode" = "static" ]; then \
			"$(LD)" -m elf_i386 -T src/user/static_elf.ld --gc-sections --no-dynamic-linker -s -u main "$(1).a" -o "$(1)"; \
		else \
			"$(LD)" -m elf_i386 -shared -Bsymbolic --hash-style=sysv --gc-sections -e main -s "$(1).a" -o "$(1)"; \
		fi; \
		rm -f "$(1).a"; \
	fi
endef

$(foreach s,$(RUST_APP_SRCS),$(eval $(call RUST_APP_RULE,bin/$(shell basename $(s) .rs | tr '[:lower:]' '[:upper:]').BIN,$(s),$(shell basename $(s) .rs | tr '[:lower:]' '[:upper:]'))))
ifneq ($(wildcard src/user/edit.rs),)
$(eval $(call RUST_APP_RULE,bin/EDIT.BIN,src/user/edit.rs,EDIT))
endif

# POSIX C Standard Library (libc.a)
bin/libc_objs/%.o: libc/src/%.c | bin/.dirs-ready
	"$(CC)" $(LIBC_CFLAGS) -c $< -o $@

bin/libc_objs/setjmp.o: libc/src/setjmp.S | bin/.dirs-ready
	"$(CC)" -m32 -ffreestanding -fPIC -c $< -o $@

bin/libc.a: $(LIBC_OBJS)
	"$(AR)" rcs $@ $(LIBC_OBJS)
	@echo "  -> Created: $@"

# Shared Libraries (libs/*.c -> bin/LIB*.SO)
define SO_RULE
$(1): $(2) | bin/.dirs-ready
	@echo "  Building shared library: $(2) -> $(1)"
	@"$(CC)" $(LIBC_CFLAGS) -c "$(2)" -o "$(1).o"
	@"$(LD)" -m elf_i386 -shared --hash-style=sysv -soname "$$(notdir $(1))" "$(1).o" -o "$(1)"
	@rm -f "$(1).o"
endef
$(foreach s,$(SO_SRCS),$(eval $(call SO_RULE,bin/LIB$(shell basename $(s) .c | tr '[:lower:]' '[:upper:]').SO,$(s))))

# C Userland Applications (compiled in parallel after libc.a)
define C_APP_RULE
$(1): $(2) bin/libc.a $(SO_BINS) src/user/static_elf.ld toolchain/cykos-high.ld
	@mode="$$$${CYKOS_LINK_MODE:-}"; \
	if [ -z "$$$$mode" ] && [ -f APP_LINKING.LST ]; then \
		mode=$$$$(awk -v app="$(3)" 'toupper($$$$1) == app { print tolower($$$$2); exit }' APP_LINKING.LST); \
	fi; \
	mode="$$$${mode:-static}"; \
	echo "  Compiling C Userland App: $(2) ($$$$mode)"; \
	"$(CC)" $(LIBC_CFLAGS) -c "$(2)" -o "$(1).o" && \
	if [ "$$$$mode" = "dynamic" ]; then \
		"$(LD)" -m elf_i386 -shared -Bsymbolic --hash-style=sysv --gc-sections -e _start -u _start "$(1).o" bin/libc.a $(SO_BINS) -o "$(1)"; \
	elif [ "$$$$mode" = "high" ]; then \
		"$(LD)" -m elf_i386 -T toolchain/cykos-high.ld -e _start --gc-sections -u _start "$(1).o" bin/libc.a -o "$(1)"; \
	else \
		"$(LD)" -m elf_i386 -T src/user/static_elf.ld -e _start --gc-sections -u _start "$(1).o" bin/libc.a -o "$(1)"; \
	fi && \
	rm -f "$(1).o"
endef
$(foreach s,$(C_APP_SRCS),$(eval $(call C_APP_RULE,bin/$(shell basename $(s) .c | tr '[:lower:]' '[:upper:]').BIN,$(s),$(shell basename $(s) .c | tr '[:lower:]' '[:upper:]'))))

# Lua interpreter (objects compiled in parallel)
bin/lua_objs/%.o: third_party/lua/%.c | bin/.dirs-ready
	"$(CC)" $(LUA_CFLAGS) -c $< -o $@

bin/lua_objs/cykos_compat.o: ports/lua/cykos_compat.c | bin/.dirs-ready
	"$(CC)" $(LUA_CFLAGS) -c $< -o $@

bin/lua_objs/main.o: ports/lua/main.c | bin/.dirs-ready
	"$(CC)" $(LUA_CFLAGS) -c $< -o $@

bin/LUA.BIN: $(LUA_OBJS) bin/libc.a src/user/static_elf.ld
	"$(LD)" -m elf_i386 -T src/user/static_elf.ld -e _start --gc-sections -u _start $(LUA_OBJS) bin/libc.a -o $@
	@echo "  -> Created: $@ ($$(wc -c < $@) bytes)"

# DoomGeneric (parallelized via jobserver $(MAKE))
bin/DOOM.BIN: bin/libc.a apps/doom/doomgeneric_cykos.c apps/doom/cykos_sound.c apps/doom/cykos_opl.c apps/doom/cykos_gm.c \
		third_party/nuked-opl3/opl3.c $(DOOM_DIR)/i_sound.c toolchain/cykos-high.ld
	@echo "Compiling DoomGeneric for CykOS..."
	@DOOM_OBJS="$$(sed -n 's/^SRC_DOOM = //p' "$(DOOM_DIR)/Makefile" | head -n 1 | tr -d '\r')"; \
	DOOM_OBJS="$${DOOM_OBJS/doomgeneric_xlib.o/doomgeneric_cykos.o cykos_sound.o cykos_opl.o cykos_gm.o}"; \
	$(MAKE) -C "$(DOOM_DIR)" -f Makefile \
		CC="$(CC)" OBJDIR=build OUTPUT="$(DOOM_OUTPUT)" \
		SRC_DOOM="$$DOOM_OBJS" VPATH=../../../apps/doom:../../../third_party/nuked-opl3 \
		CFLAGS="-m32 -ffreestanding -Os -fno-builtin -fno-stack-protector -fno-pic -fno-pie -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -DNORMALUNIX -D_DEFAULT_SOURCE -DCMAP256 -DCYKOS -DFEATURE_SOUND -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 -I../../../libc/include -I../../../third_party/nuked-opl3 -I../../../third_party/tinysoundfont -I." \
		LDFLAGS="-nostdlib -static -static-libgcc -no-pie -Wl,-m,elf_i386 -Wl,-T,../../../toolchain/cykos-high.ld -Wl,--gc-sections -Wl,--no-dynamic-linker -Wl,-u,main -Wl,-s" \
		LIBS="../../../bin/libc.a -lgcc"
	@echo "  -> Created $@ ($$(wc -c < $@) bytes)"

# Static libraries for ported software (decompression for Links). Each is
# built from its vendored source with the CykOS libc headers.
PORT_CFLAGS := -m32 -ffreestanding -O2 -fno-pic -fno-pie -fno-stack-protector \
	-fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections \
	-nostdinc -isystem libc/include -D__cykos__

# $(1) library name, $(2) source root, $(3) sources, $(4) extra CFLAGS
define PORT_LIB_RULE
$(1)_OBJS := $$(patsubst $(2)/%.c,bin/port_objs/$(1)/%.o,$(3))
bin/port_objs/$(1)/%.o: $(2)/%.c | bin/.dirs-ready
	@mkdir -p $$(dir $$@)
	@"$$(CC)" $$(PORT_CFLAGS) $(4) -c $$< -o $$@
bin/lib$(1).a: $$($(1)_OBJS)
	@echo "Archiving lib$(1).a"
	@rm -f $$@
	@ar rcs $$@ $$($(1)_OBJS)
endef

ZLIB_DIR := third_party/zlib-1.4
BROTLI_DIR := third_party/brotli-1.2.1/c
ZSTD_DIR := third_party/zstd-1.6.0/lib
BZIP2_DIR := third_party/bzip2-1.0.8
LZMA_DIR := third_party/xz-5.8.4/liblzma

ZLIB_SRCS := $(wildcard $(ZLIB_DIR)/*.c)
BROTLI_SRCS := $(wildcard $(BROTLI_DIR)/common/*.c $(BROTLI_DIR)/dec/*.c)
ZSTD_SRCS := $(wildcard $(ZSTD_DIR)/common/*.c $(ZSTD_DIR)/decompress/*.c)
BZIP2_SRCS := $(addprefix $(BZIP2_DIR)/,blocksort.c huffman.c crctable.c randtable.c compress.c decompress.c bzlib.c)
# liblzma: decoders and integrity checks only (see ports/xz/config.h)
LZMA_SRCS := $(filter-out %encoder.c %_enc.c %_mt.c %/outqueue.c %_small.c %_tablegen.c %_gen.c \
	%/hardware_cputhreads.c %/hardware_physmem.c %/price_table.c %/fastpos_table.c \
	%/block_buffer_encoder.c %/string_conversion.c %/file_info.c %/easy_preset.c \
	%/easy_buffer_encoder.c %/easy_encoder_memusage.c %/easy_decoder_memusage.c \
	%/lzma_encoder_presets.c %/lzma_encoder_optimum_fast.c %/lzma_encoder_optimum_normal.c, \
	$(wildcard $(LZMA_DIR)/*/*.c))
LZMA_CFLAGS := -DHAVE_CONFIG_H -Iports/xz $(addprefix -I$(LZMA_DIR)/,api common check lz rangecoder lzma delta simple) \
	-Ithird_party/xz-5.8.4/common

$(eval $(call PORT_LIB_RULE,z,$(ZLIB_DIR),$(ZLIB_SRCS),-DZ_HAVE_UNISTD_H))
$(eval $(call PORT_LIB_RULE,brotlidec,$(BROTLI_DIR),$(BROTLI_SRCS),-I$(BROTLI_DIR)/include))
$(eval $(call PORT_LIB_RULE,zstd,$(ZSTD_DIR),$(ZSTD_SRCS),-DZSTD_DISABLE_ASM -DZSTD_NO_INTRINSICS -I$(ZSTD_DIR) -I$(ZSTD_DIR)/common))
$(eval $(call PORT_LIB_RULE,bz2,$(BZIP2_DIR),$(BZIP2_SRCS),))
$(eval $(call PORT_LIB_RULE,lzma,$(LZMA_DIR),$(LZMA_SRCS),$(LZMA_CFLAGS)))

# Image decoders for Links' graphics mode.
PNG_DIR := third_party/libpng-1.6.59
JPEG_DIR := third_party/libjpeg-turbo-3.2.1/src
WEBP_DIR := third_party/libwebp-1.6.0/src
PNG_SRCS := $(wildcard $(PNG_DIR)/*.c)
# libjpeg-turbo: the library sources of its CMake build (8/12/16-bit
# variants come from the wrapper/ files), without SIMD.
JPEG_SRCS := $(filter-out $(JPEG_DIR)/jcstest.c $(JPEG_DIR)/jdatadst-tj.c $(JPEG_DIR)/jdatasrc-tj.c \
	$(JPEG_DIR)/jccolext.c $(JPEG_DIR)/jdcolext.c $(JPEG_DIR)/jdcol565.c $(JPEG_DIR)/jdmrgext.c \
	$(JPEG_DIR)/jdmrg565.c $(JPEG_DIR)/jstdhuff.c $(JPEG_DIR)/jpegtran.c \
	$(addprefix $(JPEG_DIR)/,jcapistd.c jccoefct.c jccolor.c jcdctmgr.c jcdiffct.c jclossls.c \
	jcmainct.c jcprepct.c jcsample.c jdapistd.c jdcoefct.c jdcolor.c jddctmgr.c jddiffct.c \
	jdlossls.c jdmainct.c jdmerge.c jdpostct.c jdsample.c jfdctfst.c jfdctint.c jidctflt.c \
	jidctfst.c jidctint.c jidctred.c jquant1.c jquant2.c jutils.c), \
	$(wildcard $(JPEG_DIR)/j*.c)) $(wildcard $(JPEG_DIR)/wrapper/j*.c)
# libwebp: decoder (encoder-only DSP files excluded); built without SSE2
# intrinsics, which need compiler headers outside the CykOS sysroot.
WEBP_SRCS := $(filter-out $(WEBP_DIR)/dsp/cost.c $(WEBP_DIR)/dsp/enc.c $(WEBP_DIR)/dsp/lossless_enc.c, \
	$(wildcard $(WEBP_DIR)/dec/*.c $(WEBP_DIR)/dsp/*.c $(WEBP_DIR)/utils/*.c))

$(eval $(call PORT_LIB_RULE,png,$(PNG_DIR),$(PNG_SRCS),-Iports/libpng -I$(PNG_DIR) -I$(ZLIB_DIR) -DPNG_ARM_NEON_OPT=0 -DPNG_INTEL_SSE_OPT=0))
$(eval $(call PORT_LIB_RULE,jpeg,$(JPEG_DIR),$(JPEG_SRCS),-Iports/libjpeg-turbo -I$(JPEG_DIR)))
$(eval $(call PORT_LIB_RULE,webp,$(WEBP_DIR),$(WEBP_SRCS),-mno-sse -mno-sse2 -I$(WEBP_DIR)/.. -I$(WEBP_DIR)))

IMAGE_LIBS := bin/libpng.a bin/libjpeg.a bin/libwebp.a
IMAGE_INCLUDES := -Iports/libpng -I$(PNG_DIR) -Iports/libjpeg-turbo -I$(JPEG_DIR) -I$(WEBP_DIR)

COMPRESSION_LIBS := bin/libz.a bin/libbrotlidec.a bin/libzstd.a bin/libbz2.a bin/liblzma.a
COMPRESSION_INCLUDES := -I$(ZLIB_DIR) -I$(BROTLI_DIR)/include -I$(ZSTD_DIR) -I$(BZIP2_DIR) -I$(LZMA_DIR)/api

# wolfSSL TLS library with OpenSSL compatibility (third_party/wolfssl-5.9.4,
# configured by ports/wolfssl/user_settings.h).
WOLFSSL_DIR := third_party/wolfssl-5.9.4
WOLFSSL_SRCS := $(wildcard $(WOLFSSL_DIR)/src/*.c) $(wildcard $(WOLFSSL_DIR)/wolfcrypt/src/*.c)
WOLFSSL_OBJS := $(patsubst $(WOLFSSL_DIR)/%.c,bin/wolfssl_objs/%.o,$(WOLFSSL_SRCS)) bin/wolfssl_objs/cykos_seed.o
WOLFSSL_CFLAGS := -m32 -ffreestanding -O2 -fno-pic -fno-pie -fno-stack-protector \
	-fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections \
	-nostdinc -isystem libc/include -D__cykos__ -DWOLFSSL_USER_SETTINGS \
	-Iports/wolfssl -I$(WOLFSSL_DIR)
# Programs using wolfSSL's OpenSSL API add these include paths.
WOLFSSL_INCLUDES := -DWOLFSSL_USER_SETTINGS -Iports/wolfssl -I$(WOLFSSL_DIR) -I$(WOLFSSL_DIR)/wolfssl

bin/wolfssl_objs/%.o: $(WOLFSSL_DIR)/%.c ports/wolfssl/user_settings.h | bin/.dirs-ready
	@mkdir -p $(dir $@)
	@"$(CC)" $(WOLFSSL_CFLAGS) -c $< -o $@

bin/wolfssl_objs/cykos_seed.o: ports/wolfssl/cykos_seed.c | bin/.dirs-ready
	@mkdir -p $(dir $@)
	@"$(CC)" $(WOLFSSL_CFLAGS) -c $< -o $@

bin/libwolfssl.a: $(WOLFSSL_OBJS)
	@echo "Archiving wolfSSL..."
	@rm -f $@
	@ar rcs $@ $(WOLFSSL_OBJS)

# tlstest: TLS client self-test (installed to /USR/BIN/TESTS)
bin/TLSTEST.BIN: apps/tls/tlstest.c bin/libwolfssl.a bin/libc.a toolchain/cykos-high.ld
	@echo "  Compiling TLS test: $<"
	@"$(CC)" $(LIBC_CFLAGS) $(WOLFSSL_INCLUDES) -c $< -o $@.o
	@"$(CC)" -m32 -nostdlib -static -no-pie -Wl,-m,elf_i386 -Wl,-T,toolchain/cykos-high.ld \
		-Wl,-e,_start -Wl,-u,_start -Wl,--gc-sections -Wl,-s \
		$@.o bin/libwolfssl.a bin/libc.a -lgcc -o $@
	@rm -f $@.o

# Links web browser, text mode (third_party/links-2.30, configured by
# ports/links/config.h). Linked for the high user address space.
LINKS_DIR := third_party/links-2.30
LINKS_SRCS := $(addprefix $(LINKS_DIR)/,$(filter %.c,$(shell sed -n 's/^links_SOURCES=//p' $(LINKS_DIR)/Makefile.am)))
LINKS_OBJS := $(patsubst $(LINKS_DIR)/%.c,bin/links_objs/%.o,$(LINKS_SRCS)) bin/links_objs/cykos_gr.o
LINKS_CFLAGS := -m32 -ffreestanding -O2 -fno-pic -fno-pie -fno-stack-protector \
	-fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections \
	-nostdinc -isystem libc/include -D__cykos__ -DHAVE_CONFIG_H \
	-Iports/links -I$(LINKS_DIR) $(WOLFSSL_INCLUDES) $(COMPRESSION_INCLUDES) $(IMAGE_INCLUDES) -w

bin/links_objs/cykos_gr.o: ports/links/cykos_gr.c ports/links/config.h | bin/.dirs-ready
	@mkdir -p bin/links_objs
	@"$(CC)" $(LINKS_CFLAGS) -c $< -o $@

bin/links_objs/%.o: $(LINKS_DIR)/%.c ports/links/config.h ports/wolfssl/user_settings.h | bin/.dirs-ready
	@mkdir -p bin/links_objs
	@"$(CC)" $(LINKS_CFLAGS) -c $< -o $@

bin/LINKS.BIN: $(LINKS_OBJS) bin/libwolfssl.a $(IMAGE_LIBS) $(COMPRESSION_LIBS) bin/libc.a toolchain/cykos-high.ld
	@echo "Linking Links web browser..."
	@"$(CC)" -m32 -nostdlib -static -no-pie -Wl,-m,elf_i386 -Wl,-T,toolchain/cykos-high.ld \
		-Wl,-e,_start -Wl,-u,_start -Wl,--gc-sections -Wl,-s \
		$(LINKS_OBJS) bin/libwolfssl.a $(IMAGE_LIBS) $(COMPRESSION_LIBS) bin/libc.a -lgcc -o $@
	@echo "  -> Created $@ ($$(wc -c < $@) bytes)"

bin/DOOM1.WAD: third_party/universal-doom/DOOM1.WAD | bin/.dirs-ready
	cp $< $@

# General MIDI SoundFont for DOOM's music (see third_party/soundfonts/README.CykOS)
bin/GENERALUSER-GS.SF2: third_party/soundfonts/GeneralUser-GS.sf2 | bin/.dirs-ready
	cp $< $@

# Disk image packaging
bin/images/os_image.bin: $(ALL_IMAGE_DEPS) makeext2.py install_bios.py ports/links/links.cfg third_party/ca-certificates/cacert.pem \
	toolchain/build-binutils-gcc.sh toolchain/build-gcc-sysroot.sh \
	toolchain/i686-cykos-gcc toolchain/cykos-high.ld bin/libc.a
	@if [ ! -x toolchain/root/usr/bin/gcc ] || [ "$${CYKOS_BUILD_TOOLCHAIN:-0}" = "1" ] || \
		[ bin/libc.a -nt toolchain/root/usr/bin/gcc ] || \
		[ toolchain/build-binutils-gcc.sh -nt toolchain/root/usr/bin/gcc ] || \
		[ toolchain/build-gcc-sysroot.sh -nt toolchain/root/usr/bin/gcc ] || \
		[ toolchain/i686-cykos-gcc -nt toolchain/root/usr/bin/gcc ] || \
		[ toolchain/cykos-high.ld -nt toolchain/root/usr/bin/gcc ]; then \
		echo "Building native Binutils & GCC toolchain for CykOS..."; \
		bash toolchain/build-binutils-gcc.sh; \
	fi
	python3 makeext2.py $@
	python3 install_bios.py $@

bin/images/cykos.img: bin/images/os_image.bin
	cp $< $@

ifeq ($(HAS_QEMU_IMG),1)
bin/images/cykos.vdi: bin/images/os_image.bin
	qemu-img convert -f raw -O vdi $< $@

bin/images/cykos.vmdk: bin/images/os_image.bin
	qemu-img convert -f raw -O vmdk $< $@

bin/images/cykos.vhd: bin/images/os_image.bin
	qemu-img convert -f raw -O vpc $< $@
else ifeq ($(HAS_VBOXMANAGE),1)
bin/images/cykos.vdi: bin/images/os_image.bin
	VBoxManage convertfromraw $< $@ --format VDI

bin/images/cykos.vmdk: bin/images/os_image.bin
	VBoxManage convertfromraw $< $@ --format VMDK

bin/images/cykos.vhd: bin/images/os_image.bin
	VBoxManage convertfromraw $< $@ --format VHD
endif

ifeq ($(HAS_XORRISO),1)
bin/images/cykos-installer.iso: bin/images/os_image.bin bin/KERNEL.ELF tools/build-installer-iso.py
	@echo "Building BIOS/UEFI CD installer ISO..."
	python3 tools/build-installer-iso.py \
		--image bin/images/os_image.bin \
		--kernel-elf bin/KERNEL.ELF \
		--output $@
endif
