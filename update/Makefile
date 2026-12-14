# Builds tantraos-updated. Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-updated

tantraos-updated: tantraos-updated.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libsystemd) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

clean:
	rm -f tantraos-updated

.PHONY: all clean
