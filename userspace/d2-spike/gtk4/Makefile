PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2
settings-gtk4: settings-gtk4.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags gtk4) -o $@ $< $(LDFLAGS) $(shell $(PKG_CONFIG) --libs gtk4)
clean:
	rm -f settings-gtk4
