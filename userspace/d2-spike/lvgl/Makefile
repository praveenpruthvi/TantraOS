# Builds settings-lvgl with LVGL compiled in (LVGL_DIR: the LVGL source tree).
# lv_conf.h is LVGL's template with the changes below, so the configuration
# is visible here rather than in a 2000-line copy.
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
WAYLAND_PROTOCOLS ?= $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
LVGL_DIR ?= lvgl
CFLAGS ?= -O2
DEPS = wayland-client wayland-cursor xkbcommon freetype2

SRCS = settings-lvgl.c $(shell find $(LVGL_DIR)/src -name '*.c') gen/wayland_xdg_shell.c gen/wayland_xdg_output.c
OBJS = $(patsubst %.c,obj/%.o,$(SRCS))
CPPFLAGS += -I. -Igen -I$(LVGL_DIR)/.. -I$(LVGL_DIR) -DLV_CONF_INCLUDE_SIMPLE $(shell $(PKG_CONFIG) --cflags $(DEPS))
CFLAGS += -ffunction-sections -fdata-sections -w

settings-lvgl: $(OBJS)
	$(CC) $(LDFLAGS) -Wl,--gc-sections -o $@ $(OBJS) $(shell $(PKG_CONFIG) --libs $(DEPS)) -lm

obj/%.o: %.c gen/lv_conf.h
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

gen/lv_conf.h: $(LVGL_DIR)/lv_conf_template.h
	mkdir -p gen
	sed -e 's|^#if 0 /\* Set this to "1"|#if 1 /* Set this to "1"|' \
	    -e 's|^#define LV_COLOR_FORMAT_DEFAULT .*|#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888|' \
	    -e 's|^#define LV_USE_STDLIB_MALLOC .*|#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB|' \
	    -e 's|^#define LV_USE_STDLIB_STRING .*|#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB|' \
	    -e 's|^#define LV_USE_STDLIB_SPRINTF .*|#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB|' \
	    -e 's|^#define LV_USE_WAYLAND 0|#define LV_USE_WAYLAND 1|' \
	    -e 's|^#define LV_USE_FREETYPE 0|#define LV_USE_FREETYPE 1|' \
	    -e 's|^#define LV_USE_LOG 0|#define LV_USE_LOG 1|' \
	    -e 's|^#define LV_LOG_PRINTF 0|#define LV_LOG_PRINTF 1|' \
	    -e 's|^#define LV_BUILD_EXAMPLES 1|#define LV_BUILD_EXAMPLES 0|' \
	    -e 's|^#define LV_BUILD_DEMOS 1|#define LV_BUILD_DEMOS 0|' \
	    $< > $@.tmp
	grep -q '^#define LV_USE_WAYLAND 1' $@.tmp && grep -q '^#if 1 /\* Set this' $@.tmp
	mv $@.tmp $@

gen/wayland_xdg_shell.c gen/wayland_xdg_shell.h:
	mkdir -p gen
	$(WAYLAND_SCANNER) client-header $(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml gen/wayland_xdg_shell.h
	$(WAYLAND_SCANNER) private-code $(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml gen/wayland_xdg_shell.c

gen/wayland_xdg_output.c gen/wayland_xdg_output.h:
	mkdir -p gen
	$(WAYLAND_SCANNER) client-header $(WAYLAND_PROTOCOLS)/unstable/xdg-output/xdg-output-unstable-v1.xml gen/wayland_xdg_output.h
	$(WAYLAND_SCANNER) private-code $(WAYLAND_PROTOCOLS)/unstable/xdg-output/xdg-output-unstable-v1.xml gen/wayland_xdg_output.c

$(OBJS): gen/wayland_xdg_shell.h gen/wayland_xdg_output.h

clean:
	rm -rf obj gen settings-lvgl
