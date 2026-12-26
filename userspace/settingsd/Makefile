# Builds tantraos-settingsd. Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-settingsd

tantraos-settingsd: tantraos-settingsd.c vpn.c vpn.h
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libsystemd) -o $@ tantraos-settingsd.c vpn.c \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

clean:
	rm -f tantraos-settingsd

.PHONY: all clean
