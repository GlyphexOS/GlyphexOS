# Host-side unit tests.
REPO   := ../..
CC     := cc
PYTHON ?= python3
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined \
          -Ihostinc -I$(REPO)/include
OUT    := $(REPO)/build/tests

.PHONY: wg all ext2 qemu render policy tz wpa ftp wl_trace update nativetest crypt tps sleep gray
all: ext2 render policy tz wpa ftp update crypt tps sleep gray wg

$(OUT)/ext2_test: ext2_test.c $(REPO)/kernel/vfs/ext2.c $(REPO)/kernel/vfs/vfs.c hostinc/glyphex/*.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) ext2_test.c $(REPO)/kernel/vfs/ext2.c $(REPO)/kernel/vfs/vfs.c $(REPO)/kernel/core/kprintf.c -o $@

ext2: $(OUT)/ext2_test
	./run_ext2_test.sh $(OUT)

qemu:
	./qemu_regress.sh

# Host render of the boot screen and the power-off screen (layout and font
# check): writes build/tests/bootscreen.pgm and poweroff.pgm.
RENDER_SRC := render_test.c $(REPO)/userspace/ui/fb.c $(REPO)/userspace/ui/bootscreen.c $(REPO)/userspace/ui/splash.c \
              $(REPO)/kernel/core/hwstatus.c $(REPO)/kernel/core/kprintf.c $(REPO)/build/gen/font_data.c \
              $(REPO)/userspace/lib/gfx.c $(REPO)/userspace/lib/ttf.c $(REPO)/userspace/lib/shape.c
WEBP_SRC := $(wildcard $(REPO)/third_party/libwebp/src/dec/*.c $(REPO)/third_party/libwebp/src/dsp/*.c $(REPO)/third_party/libwebp/src/utils/*.c)
# text shaping, as the simulator builds it
SHAPE_OBJ := $(REPO)/build/sim/harfbuzz.o $(REPO)/build/sim/sheenbidi.o
$(SHAPE_OBJ):
	$(MAKE) -C $(REPO)/tools/sim $(REPO)/build/sim/$(notdir $@)
$(OUT)/render_test: $(RENDER_SRC) $(SHAPE_OBJ) hostinc/*.h hostinc/glyphex/*.h
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -Ihostinc -I$(REPO)/include -I$(REPO)/third_party/stb -I$(REPO)/third_party/libwebp \
	    -I$(REPO)/third_party/harfbuzz -I$(REPO)/third_party/sheenbidi/Headers -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    $(RENDER_SRC) $(WEBP_SRC) $(SHAPE_OBJ) -lstdc++ -lm -o $@

render: $(OUT)/render_test
	$(OUT)/render_test $(OUT)/bootscreen.pgm 2>/dev/null
	$(OUT)/render_test $(OUT)/poweroff.pgm off 2>/dev/null
	$(OUT)/render_test $(OUT)/splash.pgm splash 2>/dev/null
	@echo "rendered $(OUT)/bootscreen.pgm, $(OUT)/splash.pgm and $(OUT)/poweroff.pgm"

# Refresh policy decisions (waveform choice, ghosting -> full refresh).
POLICY_SRC := policy_test.c $(REPO)/userspace/ui/fb.c $(REPO)/kernel/core/kprintf.c $(REPO)/build/gen/font_data.c
$(OUT)/policy_test: $(POLICY_SRC) hostinc/*.h hostinc/glyphex/*.h
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -fsanitize=address,undefined -Ihostinc -I$(REPO)/include $(POLICY_SRC) -o $@

policy: $(OUT)/policy_test
	$(OUT)/policy_test

# Time-zone rules against the host's IANA database (Python zoneinfo).
$(OUT)/tz_test: tz_test.c $(REPO)/userspace/system/timezone.c tzinc/glyphex/*.h
	@mkdir -p $(OUT)
	$(CC) -Itzinc $(CFLAGS) tz_test.c $(REPO)/userspace/system/timezone.c -o $@

tz: $(OUT)/tz_test
	./tz_test.sh $(OUT)

# WireGuard against a peer written from the protocol description (Python)
WG := $(REPO)/third_party/wireguard-lwip
$(OUT)/wg_test: wg_test.c $(WG)/wireguard.c
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -fsanitize=address,undefined -I$(REPO)/userspace/net/port -I$(REPO)/third_party/lwip/include -I$(WG) \
	    wg_test.c $(WG)/wireguard.c $(WG)/crypto.c $(wildcard $(WG)/crypto/refc/*.c) -o $@
wg: $(OUT)/wg_test
	$(PYTHON) wg_test.py $(OUT)/wg_test

# WPA2 cryptography against published vectors (userspace/net/crypto.c)
$(OUT)/wpa_test: wpa_test.c $(REPO)/userspace/net/crypto.c
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) wpa_test.c $(REPO)/userspace/net/crypto.c -o $@
wpa: $(OUT)/wpa_test
	$(OUT)/wpa_test

# The FTP server on the PC, driven by curl
$(OUT)/ftp_host: $(REPO)/userspace/net/ftp.c
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -Wall -DGX_FTP_HOST $(REPO)/userspace/net/ftp.c -o $@ -lpthread
ftp: $(OUT)/ftp_host
	./ftp_test.sh $(OUT)

# Our RTL8189FS bring-up against a fake chip: every register / RF write, to
# diff with the stock driver's (tools/wifi-emulate.py, tools/wifi-compare.py)
$(OUT)/wl_trace: wl_trace.c $(REPO)/drivers/wifi/rtl8189.c
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -Ihostinc -I$(REPO)/include wl_trace.c -o $@
wl_trace: $(OUT)/wl_trace

# The system updater on the real ext2/VFS code (tools/tests/update_test.c).
MBED := $(REPO)/third_party/mbedtls
UPDATE_SRC := update_test.c $(REPO)/userspace/system/update.c $(REPO)/kernel/vfs/ext2.c $(REPO)/kernel/vfs/vfs.c \
              $(OUT)/zip_vfs.o $(REPO)/kernel/core/kprintf.c $(MBED)/library/sha256.c $(MBED)/library/platform_util.c
# the zip reader on the VFS (on the device open/read go through it via newlib)
$(OUT)/zip_vfs.o: $(REPO)/userspace/lib/zip.c
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -fsanitize=address,undefined -Ihostinc -I$(REPO)/include -include fcntl.h -include unistd.h \
	    -Dopen=zt_open -Dread=zt_read -Dlseek=zt_lseek -Dclose=zt_close -c $< -o $@

$(OUT)/update_test: $(UPDATE_SRC) hostinc/glyphex/*.h
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -fsanitize=address,undefined -DUPDATE_TEST -Ihostinc -I$(REPO)/include -I$(MBED)/include \
	    -I$(REPO)/third_party/stb -DMBEDTLS_CONFIG_FILE='"glyphex/mbedtls_config.h"' $(UPDATE_SRC) -o $@ -lm

update: $(OUT)/update_test
	./run_update_test.sh $(OUT)

# A package with a native library for the QEMU self-test of the loader
# (apps live in GlyphexOS/apps; this fixture never ships).
NT_FLAGS := -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -mno-unaligned-access -O2 -fPIC \
            -fvisibility=hidden -I$(REPO)/include -I$(REPO)/third_party/lua
$(OUT)/nativetest.gxa: nativetest/main.lua nativetest/manifest.ini nativetest/native/nativetest.c
	@mkdir -p $(OUT)/nativetest/lib
	cp -r nativetest/main.lua nativetest/manifest.ini $(OUT)/nativetest/
	arm-none-eabi-gcc $(NT_FLAGS) -shared -nostdlib -Wl,--hash-style=sysv -Wl,-z,max-page-size=4096 \
	    nativetest/native/nativetest.c -o $(OUT)/nativetest/lib/nativetest.so
	python3 -I $(REPO)/tools/check-native-syms.py --ksyms $(REPO)/build/gen/ksyms.c $(OUT)/nativetest/lib/nativetest.so
	python3 -I $(REPO)/tools/gxpack.py $(OUT)/nativetest $@
nativetest: $(OUT)/nativetest.gxa

# Encrypted homes (gocryptfs format): userspace/system/gcfs.c, cryptfs.c on
# the ext2 driver, checked against gocryptfs data and tools/glyphex-crypt.py.
MBEDLIB   := $(REPO)/third_party/mbedtls/library
MBED_OBJ  := $(patsubst $(MBEDLIB)/%.c,$(OUT)/mbedtls-host/%.o,$(wildcard $(MBEDLIB)/*.c))
MBED_FLAGS := -std=gnu11 -O2 -ffunction-sections -fdata-sections -w -I$(REPO)/include -I$(REPO)/third_party/mbedtls/include \
              -DMBEDTLS_CONFIG_FILE='"glyphex/mbedtls_config.h"'
$(OUT)/mbedtls-host/%.o: $(MBEDLIB)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(MBED_FLAGS) -c $< -o $@
$(OUT)/libmbedtls-host.a: $(MBED_OBJ)
	@ar rcs $@ $^
CRYPT_FLAGS := -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Ihostinc -I$(REPO)/include -I$(REPO)/third_party/mbedtls/include \
               -DMBEDTLS_CONFIG_FILE='"glyphex/mbedtls_config.h"'
$(OUT)/gcfs_test: gcfs_test.c $(REPO)/userspace/system/gcfs.c $(OUT)/libmbedtls-host.a
	$(CC) $(CRYPT_FLAGS) $^ -Wl,--gc-sections -o $@
$(OUT)/cryptfs_test: cryptfs_test.c $(REPO)/userspace/system/cryptfs.c $(REPO)/userspace/system/gcfs.c $(OUT)/libmbedtls-host.a
	$(CC) $(CRYPT_FLAGS) -fsanitize=address,undefined $^ -o $@
$(OUT)/crypt_ext2_test: crypt_ext2_test.c $(REPO)/userspace/system/cryptfs.c $(REPO)/userspace/system/gcfs.c $(REPO)/kernel/vfs/ext2.c $(REPO)/kernel/vfs/vfs.c $(REPO)/kernel/core/kprintf.c $(OUT)/libmbedtls-host.a
	$(CC) $(CRYPT_FLAGS) -fsanitize=address,undefined $^ -o $@
$(OUT)/users_conv_test: users_conv_test.c $(REPO)/userspace/system/users.c $(REPO)/userspace/system/cryptfs.c $(REPO)/userspace/system/gcfs.c $(REPO)/kernel/vfs/ext2.c $(REPO)/kernel/vfs/vfs.c $(REPO)/kernel/core/kprintf.c $(OUT)/libmbedtls-host.a
	$(CC) $(CRYPT_FLAGS) -fsanitize=address,undefined $^ -o $@
crypt: $(OUT)/gcfs_test $(OUT)/cryptfs_test $(OUT)/crypt_ext2_test $(OUT)/users_conv_test
	./run_crypt_test.sh $(OUT)

# The E-Ink power chip driver against a model of the TPS65185, sleep and wake
# included (0.9.4: the chip was never woken after deep sleep).
$(OUT)/tps_test: tps_test.c $(REPO)/drivers/epdc/tps65185.c hostinc/glyphex/*.h
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -Wall -fsanitize=address,undefined -DTPS_TEST -Ihostinc -I$(REPO)/include \
	    tps_test.c $(REPO)/drivers/epdc/tps65185.c -o $@

tps: $(OUT)/tps_test
	$(OUT)/tps_test

# Sleep: what the lock screen does with the cover and the power button, and
# how the next boot judges a sleep that did not end normally.
$(OUT)/sleep_test: sleep_test.c $(REPO)/userspace/ui/lockscreen.c $(REPO)/kernel/arch/suspend.c hostinc/glyphex/*.h
	@mkdir -p $(OUT)
	sed '/ DEEP and OFF \*\/$$/,$$d' $(REPO)/kernel/arch/suspend.c > $(OUT)/suspend_head.c
	$(CC) -std=gnu11 -O1 -g -w -fsanitize=address,undefined -Ihostinc -I$(REPO)/include -I$(REPO)/third_party/mbedtls/include -I$(OUT) \
	    sleep_test.c $(REPO)/kernel/core/kprintf.c -o $@
sleep: $(OUT)/sleep_test
	$(OUT)/sleep_test

# The gray converter: pictures and books, checked with Pillow and zipfile.
GRAY_SRC := gray_test.c $(REPO)/userspace/lib/grayscale.c $(REPO)/userspace/lib/jpegwrite.c $(REPO)/userspace/lib/zip.c \
            $(REPO)/userspace/lib/gfx.c $(REPO)/userspace/lib/pngwrite.c $(REPO)/userspace/doc/doc_cbr.c $(REPO)/kernel/core/kprintf.c
$(OUT)/gray_test: $(GRAY_SRC) $(REPO)/include/glyphex/grayscale.h
	@mkdir -p $(OUT)
	$(CC) -std=gnu11 -O1 -g -w -fsanitize=address -Ihostinc -I$(REPO)/include -I$(REPO)/third_party/stb -I$(REPO)/third_party/libwebp \
	    $(GRAY_SRC) $(WEBP_SRC) -lm -o $@
gray: $(OUT)/gray_test
	python3 -I gray_test.py $(OUT)/gray_test $(OUT)/gray
