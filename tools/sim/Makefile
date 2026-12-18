# gxsim - run GlyphexOS packages on a PC (docs/sdk/simulator.md).
#   make -C tools/sim            builds build/sim/gxsim
REPO := ../..
OUT  := $(REPO)/build/sim
.DEFAULT_GOAL := $(OUT)/gxsim
CC   ?= cc
# The apps' native code (GlyphexOS/apps, cloned next to this repository) is
# linked into gxsim when it is there, so apps with native libraries run too.
APPS ?= $(REPO)/../GlyphexOS-apps
ifneq ($(wildcard $(APPS)/src/browser/native),)
APP_SRC := $(wildcard $(APPS)/src/browser/native/*.c) $(wildcard $(APPS)/src/matrix/native/*.c) $(wildcard $(APPS)/src/downloads/native/*.c) $(wildcard $(APPS)/src/bible/native/*.c) $(wildcard $(APPS)/src/chess/native/*.c) $(wildcard $(APPS)/src/mangadl/native/*.c) $(wildcard $(APPS)/src/reversi/native/*.c) $(wildcard $(APPS)/src/checkers/native/*.c) $(wildcard $(APPS)/src/go/native/*.c) $(wildcard $(APPS)/src/kdeconnect/native/*.c) \
        $(wildcard $(APPS)/third_party/olm/src/*.c) $(APPS)/third_party/olm/lib/crypto-algorithms/aes.c $(APPS)/third_party/olm/lib/crypto-algorithms/sha256.c $(APPS)/third_party/olm/lib/curve25519-donna/curve25519-donna.c \
        $(addprefix $(APPS)/third_party/quickjs/, quickjs.c libregexp.c libunicode.c cutils.c dtoa.c) $(OUT)/js_prelude.c
APP_CFLAGS := -DGXSIM_APPS -I$(APPS)/src/kdeconnect/native -I$(APPS)/src/browser/native -I$(APPS)/src/matrix/native -I$(APPS)/src/downloads/native -I$(APPS)/third_party/olm/include -I$(APPS)/third_party/olm/lib -DOLMLIB_VERSION_MAJOR=3 -DOLMLIB_VERSION_MINOR=2 -DOLMLIB_VERSION_PATCH=16 -I$(APPS)/third_party/quickjs -I$(APPS)/third_party/nanosvg -DCONFIG_VERSION=\"sim\"
APP_DEPS := $(OUT)/js_prelude.c $(OUT)/libolmcpp.a
APP_LIBS := $(OUT)/libolmcpp.a
endif
# The apps' mbedTLS configuration; with KDE Connect its superset (TLS server, certificates)
MBEDTLS_CONFIG := -DMBEDTLS_CONFIG_FILE='<mbedtls_config.h>'
ifneq ($(wildcard $(APPS)/src/kdeconnect/native/kdec_mbedtls_config.h),)
MBEDTLS_CONFIG := -DMBEDTLS_CONFIG_FILE='<kdec_mbedtls_config.h>'
endif
SRC  := sim.c net_sim.c https_sim.c $(REPO)/userspace/runtime/lapi_net.c $(REPO)/userspace/lib/dict.c $(REPO)/userspace/lib/pngwrite.c \
        $(wildcard $(REPO)/third_party/lua/*.c) \
        $(REPO)/userspace/lib/gfx.c $(REPO)/userspace/lib/zip.c $(REPO)/userspace/ui/fb.c \
        $(REPO)/userspace/system/settings.c $(REPO)/userspace/system/user.c $(REPO)/userspace/system/packages.c \
        $(REPO)/userspace/system/books.c $(REPO)/userspace/runtime/lapi.c \
        $(REPO)/userspace/runtime/lapi_gfx.c $(REPO)/kernel/core/config.c \
        $(REPO)/kernel/core/hwstatus.c $(REPO)/kernel/core/kprintf.c $(REPO)/build/gen/font_data.c \
        $(REPO)/userspace/ui/bootmenu.c $(REPO)/userspace/ui/bootscreen.c $(REPO)/userspace/ui/splash.c $(REPO)/userspace/ui/updatescreen.c \
        $(REPO)/drivers/frontlight/fl_curve.c $(REPO)/userspace/system/timezone.c $(REPO)/userspace/system/reading.c $(REPO)/userspace/system/handlers.c $(REPO)/userspace/system/notify.c $(REPO)/userspace/system/clipboard.c $(REPO)/userspace/system/storage.c $(REPO)/userspace/system/alarms.c $(REPO)/userspace/system/users.c $(REPO)/userspace/system/avatar.c $(REPO)/userspace/system/gcfs.c $(REPO)/userspace/system/cryptfs.c $(REPO)/userspace/ui/lockscreen.c $(REPO)/userspace/ui/screens.c $(REPO)/userspace/runtime/lapi_files.c $(REPO)/userspace/runtime/lapi_gray.c $(REPO)/userspace/runtime/lapi_i18n.c $(REPO)/userspace/system/i18n.c $(REPO)/userspace/lib/grayscale.c $(REPO)/userspace/lib/jpegwrite.c $(REPO)/userspace/runtime/lapi_doc.c \
        $(APP_SRC) $(wildcard $(REPO)/third_party/mbedtls/library/*.c) $(REPO)/userspace/lib/ttf.c $(REPO)/userspace/lib/shape.c $(OUT)/sheenbidi.o $(OUT)/harfbuzz.o $(wildcard $(REPO)/third_party/libwebp/src/dec/*.c $(REPO)/third_party/libwebp/src/dsp/*.c $(REPO)/third_party/libwebp/src/utils/*.c) $(wildcard $(REPO)/userspace/doc/*.c $(REPO)/userspace/doc/pdf/*.c)
CFLAGS := -std=gnu11 -O1 -g -w -DGLYPHEX_SIM -Iinc -I$(REPO)/include -I$(REPO)/third_party/lua \
          -I$(REPO)/third_party/stb -I$(REPO)/third_party/libwebp -I$(REPO)/userspace/runtime \
          -I$(REPO)/third_party/mbedtls/include -I$(REPO)/third_party/harfbuzz -I$(REPO)/third_party/sheenbidi/Headers $(APP_CFLAGS) -D_GNU_SOURCE $(MBEDTLS_CONFIG) -I$(REPO)/userspace/doc -DLUA_USE_POSIX
LDFLAGS := -Wl,--wrap=open,--wrap=stat,--wrap=rename,--wrap=fopen,--wrap=fopen64,--wrap=mkdir,--wrap=unlink -lm -lpthread

$(OUT)/js_prelude.c: $(APPS)/src/browser/native/js_prelude.js $(APPS)/tools/js2c.py
	@mkdir -p $(OUT)
	python3 -I $(APPS)/tools/js2c.py $< $@ g_js_prelude

OLMCPP := $(wildcard $(APPS)/third_party/olm/src/*.cpp)
$(OUT)/libolmcpp.a: $(OLMCPP)
	@mkdir -p $(OUT)/olm
	set -e; for f in $(OLMCPP); do c++ -O1 -g -w -fno-exceptions -fno-rtti -fpermissive -std=c++11 -I$(APPS)/third_party/olm/include -I$(APPS)/third_party/olm/lib -DOLMLIB_VERSION_MAJOR=3 -DOLMLIB_VERSION_MINOR=2 -DOLMLIB_VERSION_PATCH=16 -c $$f -o $(OUT)/olm/$$(basename $$f).o; done
	ar rcs $@ $(OUT)/olm/*.o

$(OUT)/harfbuzz.o: $(REPO)/third_party/harfbuzz/harfbuzz.cc
	@mkdir -p $(OUT)
	c++ -std=c++17 -O1 -g -w -DHB_TINY -fno-exceptions -fno-rtti -fno-threadsafe-statics -c $< -o $@
$(OUT)/sheenbidi.o: $(REPO)/third_party/sheenbidi/Source/SheenBidi.c
	@mkdir -p $(OUT)
	$(CC) -O1 -g -w -DSB_CONFIG_UNITY -DSB_CONFIG_DISABLE_SCRATCH_MEMORY -DNDEBUG -I$(REPO)/third_party/sheenbidi/Headers -I$(REPO)/third_party/sheenbidi/Source -c $< -o $@

$(OUT)/gxsim: $(SRC) $(APP_DEPS) $(wildcard inc/*.h inc/glyphex/*.h $(REPO)/include/glyphex/*.h) Makefile
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SRC) $(APP_LIBS) -o $@ $(LDFLAGS)

clean:
	rm -f $(OUT)/gxsim
