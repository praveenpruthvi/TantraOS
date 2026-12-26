# Builds the TantraOS GTK 4 + libadwaita apps. Buildroot passes CC, CFLAGS,
# LDFLAGS and PKG_CONFIG.
#
# Weather, Music and Browser need libraries an image may leave out (libsoup and
# json-glib, GStreamer, WebKitGTK): each is built only when pkg-config finds
# them, and installed only when built.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2
APPS       := tantraos-settings tantraos-clock tantraos-files tantraos-notes tantraos-calendar tantraos-gallery tantraos-memhog
ADW_CFLAGS  = $(shell $(PKG_CONFIG) --cflags libadwaita-1)
ADW_LIBS    = $(shell $(PKG_CONFIG) --libs libadwaita-1)

WEATHER_PKGS := libsoup-3.0 json-glib-1.0
MUSIC_PKGS   := gstreamer-1.0
BROWSER_PKGS := webkitgtk-6.0
has = $(shell $(PKG_CONFIG) --exists $(1) && echo y)
OPTIONAL   := $(if $(call has,$(WEATHER_PKGS)),tantraos-weather) \
              $(if $(call has,$(MUSIC_PKGS)),tantraos-music) \
              $(if $(call has,$(BROWSER_PKGS)),tantraos-browser)

all: $(APPS) $(OPTIONAL)

tantraos-%: %.c tantraos-back.h
	$(CC) $(CFLAGS) -Wall -Wextra $(ADW_CFLAGS) -o $@ $< $(LDFLAGS) $(ADW_LIBS) -lm

tantraos-weather: weather.c tantraos-back.h
	$(CC) $(CFLAGS) -Wall -Wextra $(ADW_CFLAGS) $(shell $(PKG_CONFIG) --cflags $(WEATHER_PKGS)) -o $@ $< \
		$(LDFLAGS) $(ADW_LIBS) $(shell $(PKG_CONFIG) --libs $(WEATHER_PKGS)) -lm

tantraos-music: music.c tantraos-back.h
	$(CC) $(CFLAGS) -Wall -Wextra $(ADW_CFLAGS) $(shell $(PKG_CONFIG) --cflags $(MUSIC_PKGS)) -o $@ $< \
		$(LDFLAGS) $(ADW_LIBS) $(shell $(PKG_CONFIG) --libs $(MUSIC_PKGS))

tantraos-browser: browser.c tantraos-back.h
	$(CC) $(CFLAGS) -Wall -Wextra $(ADW_CFLAGS) $(shell $(PKG_CONFIG) --cflags $(BROWSER_PKGS)) -o $@ $< \
		$(LDFLAGS) $(ADW_LIBS) $(shell $(PKG_CONFIG) --libs $(BROWSER_PKGS))

clean:
	rm -f $(APPS) tantraos-weather tantraos-music tantraos-browser

.PHONY: all clean
