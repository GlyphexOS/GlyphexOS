# GlyphexOS build
#
#   make            build build/glyphex.bin (the kernel U-Boot boots)
#   make image      build build/glyphex-sdcard.img (system only; needs stock-firmware/raw/boot-area.img)
#   make qemu       run the kernel in QEMU (i.MX6 sabrelite) with a test SD card
#   make test       run host-side unit tests (ext2 vs e2fsck, ...)
#   make packages   build the built-in packages (.gxa) into build/packages
#   make release    a system update (build/release); apps: the GlyphexOS/apps repository
#   make sim        build the package simulator build/sim/gxsim (docs/sdk/simulator.md)
#   make clean

.DEFAULT_GOAL := all
CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
NM      := $(CROSS)nm
STRIP   := $(CROSS)strip
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size
PYTHON  ?= python3

ifeq ($(QEMU),1)
BUILD   := build/qemu
EXTRA_CFLAGS := -DGLYPHEX_QEMU
else
BUILD   := build
endif
TARGET  := $(BUILD)/glyphex

CPUFLAGS := -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -mno-unaligned-access
INCLUDES := -Iinclude -Ikernel/freertos/include -Ikernel/freertos/portable/GCC/ARM_CA9 -I$(BUILD)/gen \
            -Ithird_party/lua -Ithird_party/stb -Iuserspace/net/port -Ithird_party/lwip/include -Ithird_party/libwebp \
            -Ithird_party/mbedtls/include -Ithird_party/harfbuzz -Ithird_party/sheenbidi/Headers -Ithird_party/wireguard-lwip
CFLAGS   := $(CPUFLAGS) -std=gnu11 -O2 -g3 -ffunction-sections -fdata-sections \
            -fno-common -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter \
            -Wno-missing-field-initializers -Wshadow=local $(INCLUDES) $(EXTRA_CFLAGS) -MMD -MP \
            -DMBEDTLS_CONFIG_FILE='"glyphex/mbedtls_config.h"'
ASFLAGS  := $(CPUFLAGS) -g $(INCLUDES) -MMD -MP
LDFLAGS  := $(CPUFLAGS) -T boot/linker.ld -nostartfiles -Wl,--gc-sections \
            -Wl,-Map=$(TARGET).map -Wl,--no-warn-rwx-segments \
            -Wl,--wrap=lwip_socket,--wrap=lwip_getaddrinfo
LIBS     := -Wl,--start-group -lc -lm -lgcc -Wl,--end-group

FREERTOS_SRC := $(addprefix kernel/freertos/, tasks.c queue.c list.c timers.c \
                event_groups.c stream_buffer.c portable/GCC/ARM_CA9/port.c \
                portable/MemMang/heap_3.c)
FREERTOS_ASM := kernel/freertos/portable/GCC/ARM_CA9/portASM.S

# lwIP (TCP/IP for Wi-Fi): IPv4 core, sockets API, Ethernet/ARP
LWIP_SRC := $(wildcard third_party/lwip/core/*.c third_party/lwip/core/ipv4/*.c third_party/lwip/api/*.c) \
            third_party/lwip/netif/ethernet.c

C_SRC   := $(FREERTOS_SRC) \
           $(wildcard kernel/arch/*.c kernel/core/*.c kernel/vfs/*.c) \
           $(wildcard drivers/*/*.c) \
           $(wildcard userspace/*.c userspace/*/*.c userspace/doc/pdf/*.c) \
           $(wildcard third_party/lua/*.c) \
           $(LWIP_SRC) \
           $(wildcard third_party/wireguard-lwip/*.c third_party/wireguard-lwip/crypto/refc/*.c) \
           $(wildcard third_party/libwebp/src/dec/*.c third_party/libwebp/src/dsp/*.c third_party/libwebp/src/utils/*.c) \
           $(wildcard third_party/mbedtls/library/*.c) \
           third_party/sheenbidi/Source/SheenBidi.c \
           $(BUILD)/gen/buildinfo.c $(BUILD)/gen/font_data.c
ASM_SRC := boot/start.S boot/vectors.S kernel/arch/suspend_low.S $(FREERTOS_ASM)

KOBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(C_SRC:$(BUILD)/%=%)) \
         $(patsubst %.S,$(BUILD)/obj/%.o,$(ASM_SRC:$(BUILD)/%=%)) $(BUILD)/obj/third_party/harfbuzz/harfbuzz.o
OBJS := $(KOBJS) $(BUILD)/obj/gen/ksyms.o

# ---- native libraries
# Apps are files on the card and live in their own repository (GlyphexOS/apps):
# their compiled C code ships inside their .gxa as lib/<name>.so and the
# kernel loads it on require(). The kernel exports its functions, plus the C
# library functions of tools/kernel-exports.txt, through build/gen/ksyms.c
# (tools/mkksyms.py); tools/check-native-syms.py checks a library against it.

$(BUILD)/gen/ksyms.c: $(KOBJS) tools/mkksyms.py tools/kernel-exports.txt
	@mkdir -p $(dir $@)
	$(PYTHON) -I tools/mkksyms.py --nm $(NM) --out $@ --exports tools/kernel-exports.txt \
	    --objs $(filter-out $(BUILD)/obj/gen/%,$(KOBJS))

.PHONY: all image release qemu test clean packages sim
all: $(TARGET).bin

GIT_REV := $(shell git rev-parse --short HEAD 2>/dev/null || echo "nogit")
BUILD_DATE := $(shell date -u +%Y-%m-%dT%H:%M:%SZ)

$(BUILD)/gen/buildinfo.c: FORCE
	@mkdir -p $(dir $@)
	@echo 'const char g_build_info[] = "$(BUILD_DATE) rev $(GIT_REV) gcc $(shell $(CC) -dumpversion)";' > $@.tmp
	@cmp -s $@.tmp $@ 2>/dev/null && rm $@.tmp || mv $@.tmp $@

$(BUILD)/gen/font_data.c: tools/mkfont.py
	@mkdir -p $(dir $@)
	$(PYTHON) -I tools/mkfont.py $@

$(BUILD)/obj/gen/%.o: $(BUILD)/gen/%.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -marm -c $< -o $@

FORCE:

$(BUILD)/obj/gen/%.o: $(BUILD)/gen/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Third-party code: unmodified upstream sources, built without our warnings.
$(BUILD)/obj/third_party/%.o: third_party/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w -DLUA_COMPAT_MATHLIB=0 -c $< -o $@

# HarfBuzz (text shaping) is one C++ file without exceptions, RTTI or the
# C++ library; its small configuration shapes every script we have fonts for.
$(BUILD)/obj/third_party/harfbuzz/harfbuzz.o: third_party/harfbuzz/harfbuzz.cc
	@mkdir -p $(dir $@)
	$(CROSS)g++ $(CPUFLAGS) -std=c++17 -Os -g -w -DHB_TINY -fno-exceptions -fno-rtti -fno-threadsafe-statics \
	    -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-common -MMD -MP -c $< -o $@

$(BUILD)/obj/third_party/sheenbidi/Source/SheenBidi.o: CFLAGS += -DSB_CONFIG_UNITY -DSB_CONFIG_DISABLE_SCRATCH_MEMORY \
    -DNDEBUG -Ithird_party/sheenbidi/Source

$(BUILD)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/kernel/freertos/portable/GCC/ARM_CA9/portASM.o: $(FREERTOS_ASM)
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -marm -c $< -o $@

$(BUILD)/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -marm -c $< -o $@

$(TARGET).elf: $(OBJS) boot/linker.ld
	$(CC) $(LDFLAGS) $(OBJS) $(LIBS) -o $@
	@$(SIZE) $@

# The stock U-Boot loads exactly 9216 sectors (4.5 MiB) from sector 2048: a
# bigger kernel boots cut off (see kernel/core/main.c, docs/known-issues.md).
KERNEL_MAX := 4718592
$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@
	@size=$$(stat -c %s $@); if [ $$size -gt $(KERNEL_MAX) ]; then \
	    echo "error: $@ is $$size bytes; U-Boot loads only $(KERNEL_MAX) (4.5 MiB). Move code into packages."; \
	    mv $@ $@.too-big; exit 1; fi
	@echo "kernel image: $@ ($$(stat -c %s $@) bytes)"

# The card image has the system only: apps come from the App Store.
image: $(TARGET).bin
	$(PYTHON) -I tools/mksdimage.py --kernel $(TARGET).bin --out $(BUILD)/glyphex-sdcard.img

# A GitHub release: the update for devices (build/release/). The App Store
# is the GlyphexOS/apps repository (make repo there; tools/publish.sh).
release: $(TARGET).bin
	$(PYTHON) -I tools/mkrelease.py --kernel $(TARGET).bin --out $(BUILD)/release

qemu:
	$(MAKE) QEMU=1
	tools/run-qemu.sh

test:
	$(MAKE) -C tools/tests

packages:
	@for d in packages/*/; do $(PYTHON) -I tools/gxpack.py $$d build/packages/$$(basename $$d).gxa || exit 1; done

sim: $(BUILD)/gen/font_data.c
	$(MAKE) -C tools/sim

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
