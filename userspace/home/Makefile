# Builds tantraos-home. Buildroot passes CC, CFLAGS, LDFLAGS, PKG_CONFIG,
# WAYLAND_SCANNER, XDG_SHELL_XML and TANTRAOS_SHELL_XML; the defaults below work
# on a Linux host too.
PKG_CONFIG      ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
XDG_SHELL_XML   ?= $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
TANTRAOS_SHELL_XML ?= ../tantraos-shell/protocol/tantraos-shell-v1.xml
CFLAGS          ?= -O2

DEPS_CFLAGS := $(shell $(PKG_CONFIG) --cflags wayland-client cairo pangocairo libsystemd)
DEPS_LIBS   := $(shell $(PKG_CONFIG) --libs wayland-client cairo pangocairo libsystemd) -lm

all: tantraos-home

xdg-shell-client-protocol.h: $(XDG_SHELL_XML)
	$(WAYLAND_SCANNER) client-header $< $@

xdg-shell-protocol.c: $(XDG_SHELL_XML)
	$(WAYLAND_SCANNER) private-code $< $@

tantraos-shell-v1-client-protocol.h: $(TANTRAOS_SHELL_XML)
	$(WAYLAND_SCANNER) client-header $< $@

tantraos-shell-v1-protocol.c: $(TANTRAOS_SHELL_XML)
	$(WAYLAND_SCANNER) private-code $< $@

GENERATED := xdg-shell-protocol.c xdg-shell-client-protocol.h \
	tantraos-shell-v1-protocol.c tantraos-shell-v1-client-protocol.h

tantraos-home: tantraos-home.c keyboards.h $(GENERATED)
	$(CC) $(CFLAGS) -Wall -Wextra -I. $(DEPS_CFLAGS) -o $@ tantraos-home.c \
		xdg-shell-protocol.c tantraos-shell-v1-protocol.c $(LDFLAGS) $(DEPS_LIBS)

clean:
	rm -f tantraos-home $(GENERATED)

.PHONY: all clean
