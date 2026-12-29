# Builds tantraos-settingsd. Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-settingsd tantraos-timezone

tantraos-settingsd: tantraos-settingsd.c vpn.c time.c volume.c vpn.h time.h volume.h
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libsystemd alsa) -o $@ tantraos-settingsd.c vpn.c time.c volume.c \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd alsa)

tantraos-timezone: tantraos-timezone.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libsoup-3.0) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsoup-3.0)

clean:
	rm -f tantraos-settingsd tantraos-timezone

.PHONY: all clean
