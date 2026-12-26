# Builds tantraos-app, the app package installer. Buildroot passes CC, CFLAGS,
# LDFLAGS and PKG_CONFIG.
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2

all: tantraos-app

tantraos-app: tantraos-app.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell $(PKG_CONFIG) --cflags hogweed zlib) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs hogweed nettle zlib)

clean:
	rm -f tantraos-app

.PHONY: all clean

# Tests on a PC (make test-appinstall at the top): built for the PC with the
# build output's host nettle and zlib, run as a fake root (unshare -r) with
# every path under a scratch folder.
HOST    ?= ../../out/host
TESTDIR ?= /tmp/tantraos-app-test
test-host:
	mkdir -p $(TESTDIR)
	gcc -O2 -Wall -Wextra -DROOT_PREFIX='"$(TESTDIR)/root"' -I$(HOST)/include -o $(TESTDIR)/tantraos-app \
		tantraos-app.c -L$(HOST)/lib -Wl,-rpath,$(HOST)/lib -lhogweed -lnettle -lz
	python3 test-host.py $(TESTDIR)/tantraos-app $(TESTDIR)/root

.PHONY: test-host
