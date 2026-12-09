# GlyphexOS build
#
#   make            build build/glyphex.bin (the kernel U-Boot boots)
#   make image      build build/glyphex-sdcard.img (needs stock-firmware/raw/boot-area.img)
#   make qemu       run the kernel in QEMU (i.MX6 sabrelite) with a test SD card
#   make test       run host-side unit tests (ext2 vs e2fsck, ...)
#   make packages   build the bundled packages (.gxa) into build/packages
#   make sim        build the package simulator build/sim/gxsim (docs/sdk/simulator.md)
#   make clean

CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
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
            -Ithird_party/lua -Ithird_party/stb -Iuserspace/net/port -Ithird_party/lwip/include
CFLAGS   := $(CPUFLAGS) -std=gnu11 -O2 -g3 -ffunction-sections -fdata-sections \
            -fno-common -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter \
            -Wno-missing-field-initializers -Wshadow=local $(INCLUDES) $(EXTRA_CFLAGS) -MMD -MP
ASFLAGS  := $(CPUFLAGS) -g $(INCLUDES) -MMD -MP
LDFLAGS  := $(CPUFLAGS) -T boot/linker.ld -nostartfiles -Wl,--gc-sections \
            -Wl,-Map=$(TARGET).map -Wl,--no-warn-rwx-segments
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
           $(BUILD)/gen/buildinfo.c $(BUILD)/gen/font_data.c
ASM_SRC := boot/start.S boot/vectors.S $(FREERTOS_ASM) $(BUILD)/gen/waveform_blob.S

OBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(C_SRC:$(BUILD)/%=%)) \
        $(patsubst %.S,$(BUILD)/obj/%.o,$(ASM_SRC:$(BUILD)/%=%))

.PHONY: all image qemu test clean packages sim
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

# The device's waveform (tools/extract-waveform.sh) is linked into the kernel
# as a fallback for when the SD card cannot be read. Proprietary: build/ is
# git-ignored.
WAVEFORM_FW := $(wildcard waveforms/epdc.fw)
$(BUILD)/gen/waveform_blob.S: $(WAVEFORM_FW) Makefile
	@mkdir -p $(dir $@)
	@printf '\t.section .rodata.waveform, "a"\n\t.balign 64\n\t.global g_builtin_waveform\ng_builtin_waveform:\n' > $@
	@$(if $(WAVEFORM_FW),printf '\t.incbin "%s"\n' "$(abspath $(WAVEFORM_FW))" >> $@,echo "warning: waveforms/epdc.fw missing, kernel has no built-in waveform")
	@printf '\t.global g_builtin_waveform_end\ng_builtin_waveform_end:\n' >> $@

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

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@
	@echo "kernel image: $@ ($$(stat -c %s $@) bytes)"

image: $(TARGET).bin
	$(PYTHON) -I tools/mksdimage.py --kernel $(TARGET).bin --out $(BUILD)/glyphex-sdcard.img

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
