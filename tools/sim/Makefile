# gxsim - run GlyphexOS packages on a PC (docs/sdk/simulator.md).
#   make -C tools/sim            builds build/sim/gxsim
REPO := ../..
OUT  := $(REPO)/build/sim
.DEFAULT_GOAL := $(OUT)/gxsim
CC   ?= cc
SRC  := sim.c net_sim.c https_sim.c $(REPO)/userspace/runtime/lapi_net.c $(REPO)/userspace/lib/dict.c $(REPO)/userspace/lib/pngwrite.c \
        $(wildcard $(REPO)/third_party/lua/*.c) \
        $(REPO)/userspace/lib/gfx.c $(REPO)/userspace/lib/zip.c $(REPO)/userspace/ui/fb.c \
        $(REPO)/userspace/system/settings.c $(REPO)/userspace/system/user.c $(REPO)/userspace/system/packages.c \
        $(REPO)/userspace/system/books.c $(REPO)/userspace/runtime/lapi.c \
        $(REPO)/userspace/runtime/lapi_gfx.c $(REPO)/kernel/core/config.c \
        $(REPO)/kernel/core/hwstatus.c $(REPO)/kernel/core/kprintf.c $(REPO)/build/gen/font_data.c \
        $(REPO)/userspace/ui/bootmenu.c $(REPO)/userspace/ui/bootscreen.c \
        $(REPO)/drivers/frontlight/fl_curve.c $(REPO)/userspace/system/timezone.c $(REPO)/userspace/system/reading.c $(REPO)/userspace/system/handlers.c $(REPO)/userspace/system/notify.c $(REPO)/userspace/runtime/lapi_files.c $(REPO)/userspace/runtime/lapi_doc.c \
        $(wildcard $(REPO)/packages/browser/native/*.c) $(wildcard $(REPO)/packages/matrix/native/*.c) $(wildcard $(REPO)/packages/downloads/native/*.c) $(wildcard $(REPO)/packages/bible/native/*.c) \
        $(wildcard $(REPO)/third_party/olm/src/*.c) $(REPO)/third_party/olm/lib/crypto-algorithms/aes.c $(REPO)/third_party/olm/lib/crypto-algorithms/sha256.c $(REPO)/third_party/olm/lib/curve25519-donna/curve25519-donna.c $(wildcard $(REPO)/third_party/mbedtls/library/*.c) \
        $(addprefix $(REPO)/third_party/quickjs/, quickjs.c libregexp.c libunicode.c cutils.c dtoa.c) $(OUT)/js_prelude.c $(REPO)/userspace/lib/ttf.c $(wildcard $(REPO)/third_party/libwebp/src/dec/*.c $(REPO)/third_party/libwebp/src/dsp/*.c $(REPO)/third_party/libwebp/src/utils/*.c) $(wildcard $(REPO)/userspace/doc/*.c $(REPO)/userspace/doc/pdf/*.c)
CFLAGS := -std=gnu11 -O1 -g -w -DGLYPHEX_SIM -Iinc -I$(REPO)/include -I$(REPO)/third_party/lua \
          -I$(REPO)/third_party/stb -I$(REPO)/third_party/libwebp -I$(REPO)/userspace/runtime \
          -I$(REPO)/third_party/mbedtls/include -I$(REPO)/packages/browser/native -I$(REPO)/packages/matrix/native -I$(REPO)/packages/downloads/native -I$(REPO)/third_party/olm/include -I$(REPO)/third_party/olm/lib -DOLMLIB_VERSION_MAJOR=3 -DOLMLIB_VERSION_MINOR=2 -DOLMLIB_VERSION_PATCH=16 -I$(REPO)/third_party/quickjs -D_GNU_SOURCE -DCONFIG_VERSION=\"sim\" -DMBEDTLS_CONFIG_FILE='<mbedtls_config.h>' -I$(REPO)/userspace/doc -DLUA_USE_POSIX
LDFLAGS := -Wl,--wrap=open,--wrap=stat,--wrap=rename,--wrap=fopen,--wrap=mkdir,--wrap=unlink -lm -lpthread

$(OUT)/js_prelude.c: $(REPO)/packages/browser/native/js_prelude.js $(REPO)/tools/js2c.py
	@mkdir -p $(OUT)
	python3 -I $(REPO)/tools/js2c.py $< $@ g_js_prelude

OLMCPP := $(wildcard $(REPO)/third_party/olm/src/*.cpp)
$(OUT)/libolmcpp.a: $(OLMCPP)
	@mkdir -p $(OUT)/olm
	set -e; for f in $(OLMCPP); do c++ -O1 -g -w -fno-exceptions -fno-rtti -fpermissive -std=c++11 -I$(REPO)/third_party/olm/include -I$(REPO)/third_party/olm/lib -DOLMLIB_VERSION_MAJOR=3 -DOLMLIB_VERSION_MINOR=2 -DOLMLIB_VERSION_PATCH=16 -c $$f -o $(OUT)/olm/$$(basename $$f).o; done
	ar rcs $@ $(OUT)/olm/*.o

$(OUT)/gxsim: $(SRC) $(OUT)/js_prelude.c $(OUT)/libolmcpp.a $(wildcard inc/*.h inc/glyphex/*.h $(REPO)/include/glyphex/*.h $(REPO)/packages/browser/native/*.h) Makefile
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SRC) $(OUT)/libolmcpp.a -o $@ $(LDFLAGS)

clean:
	rm -f $(OUT)/gxsim
