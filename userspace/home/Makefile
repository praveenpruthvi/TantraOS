# Builds tantraos-home. Buildroot passes CC, CFLAGS, LDFLAGS, PKG_CONFIG,
# WAYLAND_SCANNER and XDG_SHELL_XML; the defaults below work on a Linux host too.
PKG_CONFIG      ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
XDG_SHELL_XML   ?= $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
CFLAGS          ?= -O2

DEPS_CFLAGS := $(shell $(PKG_CONFIG) --cflags wayland-client cairo)
DEPS_LIBS   := $(shell $(PKG_CONFIG) --libs wayland-client cairo) -lm

all: tantraos-home

xdg-shell-client-protocol.h: $(XDG_SHELL_XML)
	$(WAYLAND_SCANNER) client-header $< $@

xdg-shell-protocol.c: $(XDG_SHELL_XML)
	$(WAYLAND_SCANNER) private-code $< $@

tantraos-home: tantraos-home.c xdg-shell-protocol.c xdg-shell-client-protocol.h
	$(CC) $(CFLAGS) -Wall -Wextra -I. $(DEPS_CFLAGS) -o $@ tantraos-home.c xdg-shell-protocol.c $(LDFLAGS) $(DEPS_LIBS)

clean:
	rm -f tantraos-home xdg-shell-protocol.c xdg-shell-client-protocol.h

.PHONY: all clean
