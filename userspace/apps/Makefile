# Builds the TantraOS GTK 4 + libadwaita apps. Buildroot passes CC, CFLAGS,
# LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2
APPS       := tantraos-settings tantraos-clock tantraos-files tantraos-notes tantraos-calendar tantraos-gallery tantraos-memhog
ADW_CFLAGS  = $(shell $(PKG_CONFIG) --cflags libadwaita-1)
ADW_LIBS    = $(shell $(PKG_CONFIG) --libs libadwaita-1)

all: $(APPS)

tantraos-%: %.c
	$(CC) $(CFLAGS) -Wall -Wextra $(ADW_CFLAGS) -o $@ $< $(LDFLAGS) $(ADW_LIBS) -lm

clean:
	rm -f $(APPS)

.PHONY: all clean
