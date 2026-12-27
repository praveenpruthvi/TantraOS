# Builds tantraos-devd and tantraos-dev-shell. Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-devd tantraos-dev-shell

tantraos-devd tantraos-dev-shell: %: %.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libsystemd) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

clean:
	rm -f tantraos-devd tantraos-dev-shell

.PHONY: all clean
