# Calculator: GNOME Calculator 48.1, built with its own build system (meson
# and Vala) against the TantraOS SDK, as an app package (../app.mk).
#
# 48 is the newest series without Blueprint UI files: 49 and later need
# blueprint-compiler, which needs GObject Introspection data the system does
# not build. It works with the system's GTK 4.22 and libadwaita 1.9. Its
# libraries (GtkSourceView, libgee, libsoup, libxml2, mpfr, mpc) are part of
# the TantraOS platform (sdk/README.md).
#
# The source is the release tarball, checked against GNOME's published hash.
# It is not downloaded here: put it in dl/pkg/gnome-calculator/ (a system
# build that had the old gnome-calculator package already left it there).
APP_ID      := org.gnome.Calculator
APP_NAME    := Calculator
APP_VERSION := 48.1
PKGS        := gtk4 libadwaita-1 gtksourceview-5 gee-0.8 libsoup-3.0 libxml-2.0 mpfr mpc
STAGE_RULE  := stage

include ../app.mk

TARBALL     ?= $(TOP)/dl/pkg/gnome-calculator/gnome-calculator-$(APP_VERSION).tar.xz
SHA256      := bc4bd41a9ba190f45cbee0d8c6752cdc5d28b0cef1c6bd0c01e2dae1f3c19162
SRC         := $(BUILD)/gnome-calculator-$(APP_VERSION)
# the SDK's tools first: meson, ninja, valac, glib-compile-resources/schemas
ENV         := PATH=$(HOSTDIR)/bin:$(HOSTDIR)/sbin:$$PATH STAGING_DIR=$(HOSTDIR)/$(notdir $(CC:-gcc=))/sysroot

$(SRC)/.unpacked: $(TARBALL) $(wildcard patches/*.patch)
	@test -f $(TARBALL) || { echo "$(TARBALL) is missing"; exit 1; }
	echo "$(SHA256)  $(TARBALL)" | sha256sum -c --quiet
	rm -rf $(SRC) && mkdir -p $(BUILD)
	tar -xJf $(TARBALL) -C $(BUILD)
	for p in patches/*.patch; do patch -d $(SRC) -p1 < $$p || exit 1; done
	# not built: the help pages (need itstool and a help viewer), the GNOME
	# Shell search provider and the tests
	sed -i "/^subdir('help')/d; /^subdir('search-provider')/d; /^subdir('tests')/d" $(SRC)/meson.build
	touch $@

$(BUILD)/b/build.ninja: $(SRC)/.unpacked
	rm -rf $(BUILD)/b
	cd $(SRC) && $(ENV) VALAFLAGS="--vapidir=$(TOP)/sdk/vapi" meson setup $(BUILD)/b \
		--cross-file $(HOSTDIR)/etc/meson/cross-compilation.conf \
		--prefix=/app --buildtype=release --strip \
		-Ddisable-introspection=true -Ddoc=false -Dui-tests=false

stage: $(BUILD)/b/build.ninja
	$(ENV) ninja -C $(BUILD)/b
	rm -rf $(BUILD)/dest $(ROOT)
	$(ENV) DESTDIR=$(BUILD)/dest meson install -C $(BUILD)/b --no-rebuild --quiet
	mv $(BUILD)/dest/app $(ROOT)
	# for software centres and developers, not needed on the phone
	rm -rf $(ROOT)/share/metainfo $(ROOT)/include $(ROOT)/lib/pkgconfig $(ROOT)/share/vala \
		$(ROOT)/share/gir-1.0 $(ROOT)/share/man $(ROOT)/lib/libgcalc-2.so $(ROOT)/lib/libgci-1.so
	# its own libraries are in /app/lib: tantraos-app-run puts that in LD_LIBRARY_PATH
	# its settings schema, compiled where GLib finds it (/app/share is in XDG_DATA_DIRS)
	$(ENV) glib-compile-schemas $(ROOT)/share/glib-2.0/schemas
	# TantraOS home screen: settings kept in a file in the app's own data (the
	# system has no dconf), the icon's colours and glyph, and no pop-up keyboard
	# over its own keypad
	sed -i 's/^Exec=gnome-calculator.*/Exec=env GSETTINGS_BACKEND=keyfile gnome-calculator/; /^TryExec=/d; /^DBusActivatable=/d' \
		$(ROOT)/share/applications/$(APP_ID).desktop
	printf 'X-TantraOS-Colors=#a3a3a3;#525252\nX-TantraOS-Glyph=calc\nX-TantraOS-Keyboard=no\n' \
		>> $(ROOT)/share/applications/$(APP_ID).desktop

.PHONY: stage
