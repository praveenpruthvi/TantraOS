# Builds the TantraOS system app (Settings) and the memory test helper.
# Buildroot passes CC, CFLAGS, LDFLAGS and PKG_CONFIG. Every other app is a
# package of its own, built apart from the system (apps/README.md).
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2
APPS       := tantraos-settings tantraos-memhog
ADW_CFLAGS  = $(shell $(PKG_CONFIG) --cflags libadwaita-1 json-glib-1.0)
ADW_LIBS    = $(shell $(PKG_CONFIG) --libs libadwaita-1)
JSON_LIBS   = $(shell $(PKG_CONFIG) --libs json-glib-1.0)

all: $(APPS)

tantraos-settings: LIBS = $(JSON_LIBS)

tantraos-%: %.c
	$(CC) $(CFLAGS) -Wall -Wextra $(ADW_CFLAGS) -o $@ $< $(LDFLAGS) $(ADW_LIBS) $(LIBS) -lm

clean:
	rm -f $(APPS)

.PHONY: all clean
