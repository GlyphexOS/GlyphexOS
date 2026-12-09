# gxsim - run GlyphexOS packages on a PC (docs/sdk/simulator.md).
#   make -C tools/sim            builds build/sim/gxsim
REPO := ../..
OUT  := $(REPO)/build/sim
CC   ?= cc
SRC  := sim.c net_sim.c $(REPO)/userspace/runtime/lapi_net.c $(REPO)/userspace/lib/dict.c $(REPO)/userspace/lib/pngwrite.c \
        $(wildcard $(REPO)/third_party/lua/*.c) \
        $(REPO)/userspace/lib/gfx.c $(REPO)/userspace/lib/zip.c $(REPO)/userspace/ui/fb.c \
        $(REPO)/userspace/system/settings.c $(REPO)/userspace/system/packages.c \
        $(REPO)/userspace/system/books.c $(REPO)/userspace/runtime/lapi.c \
        $(REPO)/userspace/runtime/lapi_gfx.c $(REPO)/kernel/core/config.c \
        $(REPO)/kernel/core/hwstatus.c $(REPO)/kernel/core/kprintf.c $(REPO)/build/gen/font_data.c \
        $(REPO)/userspace/ui/bootmenu.c $(REPO)/userspace/ui/bootscreen.c \
        $(REPO)/drivers/frontlight/fl_curve.c $(REPO)/userspace/system/timezone.c $(REPO)/userspace/system/reading.c $(REPO)/userspace/runtime/lapi_doc.c \
        $(wildcard $(REPO)/packages/browser/native/*.c) $(wildcard $(REPO)/third_party/mbedtls/library/*.c) $(REPO)/userspace/lib/ttf.c $(wildcard $(REPO)/userspace/doc/*.c $(REPO)/userspace/doc/pdf/*.c)
CFLAGS := -std=gnu11 -O1 -g -w -DGLYPHEX_SIM -Iinc -I$(REPO)/include -I$(REPO)/third_party/lua \
          -I$(REPO)/third_party/stb -I$(REPO)/userspace/runtime \
          -I$(REPO)/third_party/mbedtls/include -I$(REPO)/packages/browser/native -DMBEDTLS_CONFIG_FILE='<mbedtls_config.h>' -I$(REPO)/userspace/doc -DLUA_USE_POSIX
LDFLAGS := -Wl,--wrap=open,--wrap=stat,--wrap=rename,--wrap=fopen,--wrap=mkdir,--wrap=unlink -lm

$(OUT)/gxsim: $(SRC) $(wildcard inc/*.h inc/glyphex/*.h $(REPO)/include/glyphex/*.h $(REPO)/packages/browser/native/*.h) Makefile
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SRC) -o $@ $(LDFLAGS)

clean:
	rm -f $(OUT)/gxsim
