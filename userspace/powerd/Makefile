# Builds tantraos-powerd and tantraos-charger-ui. Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-powerd tantraos-charger-ui

tantraos-powerd: tantraos-powerd.c
	$(CC) $(CFLAGS) -Wall -Wextra -pthread $(shell $(PKG_CONFIG) --cflags libsystemd) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

tantraos-charger-ui: tantraos-charger-ui.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags libdrm cairo) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libdrm cairo) -lm

clean:
	rm -f tantraos-powerd tantraos-charger-ui

.PHONY: all clean
