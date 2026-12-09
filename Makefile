# GlyphexOS build
#
#   make            build build/glyphex.bin (the kernel U-Boot boots)
#   make image      build build/glyphex-sdcard.img (needs stock-firmware/raw/boot-area.img)
#   make qemu       run the kernel in QEMU (i.MX6 sabrelite) with a test SD card
#   make test       run host-side unit tests (ext2 vs e2fsck, ...)
#   make packages   build the bundled packages (.gxa) into build/packages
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
ASM_SRC := boot/start.S boot/vectors.S $(FREERTOS_ASM)

KOBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(C_SRC:$(BUILD)/%=%)) \
         $(patsubst %.S,$(BUILD)/obj/%.o,$(ASM_SRC:$(BUILD)/%=%))
OBJS := $(KOBJS) $(BUILD)/obj/gen/ksyms.o

# ---- native libraries of the bundled packages (docs/sdk/native.md)
# Apps are files on the card: their compiled C code ships inside their .gxa
# as lib/<name>.so and the kernel loads it on require(). The kernel exports
# its functions to them through build/gen/ksyms.c (tools/mkksyms.py).
NATIVE_CFLAGS  := $(CPUFLAGS) -std=gnu11 -O2 -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections \
                  -fno-common -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter \
                  -Wno-missing-field-initializers -Wshadow=local $(INCLUDES) $(EXTRA_CFLAGS) -MMD -MP
NATIVE_LDFLAGS := $(CPUFLAGS) -shared -nostdlib -Wl,--gc-sections -Wl,-z,max-page-size=4096 \
                  -Wl,--hash-style=sysv -Wl,-z,noexecstack

# Browser: the web engine + mbedTLS -> packages/browser/lib/web.so
WEB_CFLAGS := -Ipackages/browser/native -Ithird_party/mbedtls/include -DMBEDTLS_CONFIG_FILE='<mbedtls_config.h>'
WEB_OBJS   := $(patsubst %.c,$(BUILD)/native/%.o,$(wildcard packages/browser/native/*.c)) \
              $(patsubst %.c,$(BUILD)/native/%.o,$(wildcard third_party/mbedtls/library/*.c))
NATIVE_LIBS := $(BUILD)/native/web.so

$(BUILD)/native/packages/%.o: packages/%.c
	@mkdir -p $(dir $@)
	$(CC) $(NATIVE_CFLAGS) $(WEB_CFLAGS) -c $< -o $@

$(BUILD)/native/third_party/%.o: third_party/%.c
	@mkdir -p $(dir $@)
	$(CC) $(NATIVE_CFLAGS) $(WEB_CFLAGS) -w -c $< -o $@

$(BUILD)/native/web.so: $(WEB_OBJS)
	$(CC) $(NATIVE_LDFLAGS) -Wl,-soname,web.so $(WEB_OBJS) -o $@.full
	$(STRIP) --strip-unneeded $@.full -o $@
	@mkdir -p packages/browser/lib && cp $@ packages/browser/lib/web.so
	@echo "native library: $@ -> packages/browser/lib/web.so"

$(BUILD)/gen/ksyms.c: $(KOBJS) $(NATIVE_LIBS) tools/mkksyms.py tools/kernel-exports.txt
	@mkdir -p $(dir $@)
	$(PYTHON) -I tools/mkksyms.py --nm $(NM) --out $@ --exports tools/kernel-exports.txt --libs $(NATIVE_LIBS) \
	    --objs $(filter-out $(BUILD)/obj/gen/%,$(KOBJS))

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

# The stock U-Boot loads exactly 9216 sectors (4.5 MiB) from sector 2048: a
# bigger kernel boots cut off (see kernel/core/main.c, docs/known-issues.md).
KERNEL_MAX := 4718592
$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@
	@size=$$(stat -c %s $@); if [ $$size -gt $(KERNEL_MAX) ]; then \
	    echo "error: $@ is $$size bytes; U-Boot loads only $(KERNEL_MAX) (4.5 MiB). Move code into packages."; \
	    mv $@ $@.too-big; exit 1; fi
	@echo "kernel image: $@ ($$(stat -c %s $@) bytes)"

image: $(TARGET).bin
	$(PYTHON) -I tools/mksdimage.py --kernel $(TARGET).bin --out $(BUILD)/glyphex-sdcard.img

qemu:
	$(MAKE) QEMU=1
	tools/run-qemu.sh

test:
	$(MAKE) -C tools/tests

packages: $(NATIVE_LIBS)
	@for d in packages/*/; do $(PYTHON) -I tools/gxpack.py $$d build/packages/$$(basename $$d).gxa || exit 1; done

sim: $(BUILD)/gen/font_data.c
	$(MAKE) -C tools/sim

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d) $(WEB_OBJS:.o=.d)
