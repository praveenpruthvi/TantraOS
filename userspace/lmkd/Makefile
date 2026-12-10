# Builds tantraos-lmkd. Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-lmkd

tantraos-lmkd: tantraos-lmkd.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libsystemd) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

clean:
	rm -f tantraos-lmkd

.PHONY: all clean
