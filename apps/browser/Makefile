# Browser: GNOME Web (Epiphany) 50.6 on the system's WebKitGTK, built with its
# own build system (meson) against the TantraOS SDK, as an app package
# (../app.mk).
#
# Ours: patches/ (session cookies kept, memory limit, the phone's Back, page
# fullscreen, a shorter menu), tantraos.gschema.override (the phone's defaults)
# and the desktop file. ui/ holds GNOME Web's interface files, made from its
# Blueprint sources by make-ui.sh, because blueprint-compiler needs GObject
# Introspection data the system does not build.
#
# The libraries only GNOME Web needs come with it, in /app/lib: gcr, libportal,
# libarchive. WebKitGTK and GStreamer are the system's.
#
# The sources are release tarballs, checked against their published hashes.
# They are not downloaded here: put them in dl/apps/ (README.md, "Browser").
APP_ID      := org.tantraos.apps.Browser
APP_NAME    := Browser
APP_VERSION := 50.6
PKGS        := webkitgtk-6.0 webkitgtk-web-process-extension-6.0 gstreamer-1.0 gtk4-unix-print \
	libsecret-1 p11-kit-1 hogweed json-glib-1.0 libsoup-3.0 libxml-2.0 sqlite3
STAGE_RULE  := stage

include ../app.mk

SRCDIR := $(TOP)/dl/apps
HERE   := $(CURDIR)
TUPLE  := $(notdir $(CC:-gcc=))
EPHY   := epiphany-$(APP_VERSION)
GCR    := gcr-4.4.0.1
PORTAL := libportal-0.11.0
ARCHIVE := libarchive-3.8.10
SCHEMAS := gsettings-desktop-schemas-45.0
ISO    := iso-codes-4.20.1

SHA_epiphany := 458222a8694cfc914e7a2d6de9879067001a8d65e00a907d96112059c67ad446
SHA_gcr      := 0c3c341e49f9f4f2532a4884509804190a0c2663e6120360bb298c5d174a8098
SHA_portal   := abb9e452a1c372133bd3eb8f0bb30d07b2d0a8fb02001c4155cf287555db4040
SHA_archive  := 56cad765459d5ee25a3b761f90c47d99379d28297fbfb72d908880d6b875fb96
SHA_schemas  := 365c8d04daf79b38c8b3dc9626349a024f9e4befdd31fede74b42f7a9fbe0ae2
SHA_iso      := 5d551f3ddb32548c4321e9011720fd97751af0107592f79ebffc939bd32f2268

# The SDK's tools first: meson, ninja, glib-compile-resources/schemas. The app's
# own libraries are installed in $(DEP)/app; pkg-config puts the sysroot in
# front of every path, so their prefix is written relative to it (DEPPREFIX).
ENV       := PATH=$(HOSTDIR)/bin:$(HOSTDIR)/sbin:$$PATH STAGING_DIR=$(HOSTDIR)/$(TUPLE)/sysroot
DEP       := $(BUILD)/dep
DEPPREFIX := /../../../apps-build/$(APP_ID)/dep/app
DEPPC     := $(DEP)/app/lib/pkgconfig:$(DEP)/app/share/pkgconfig
MESON     := meson setup --cross-file $(HOSTDIR)/etc/meson/cross-compilation.conf \
	--prefix=/app --libdir=lib --buildtype=release --strip -Dpkg_config_path=$(DEPPC)
FIX_PC     = find $(DEP)/app -name '*.pc' -exec sed -i -E 's/^prefix=.*/prefix=@/; s/(=|-I|-L)\/app/\1@/g; s|@|$(DEPPREFIX)|g' {} +

# $(call unpack,tarball,sha256)
define unpack
	@test -f $(SRCDIR)/$(1) || { echo "$(SRCDIR)/$(1) is missing (apps/README.md, Browser)"; exit 1; }
	echo "$(2)  $(SRCDIR)/$(1)" | sha256sum -c --quiet
	mkdir -p $(BUILD)
	tar -xJf $(SRCDIR)/$(1) -C $(BUILD)
endef

$(BUILD)/.libarchive:
	rm -rf $(BUILD)/$(ARCHIVE)
	$(call unpack,$(ARCHIVE).tar.xz,$(SHA_archive))
	cd $(BUILD)/$(ARCHIVE) && $(ENV) CC=$(CC) CFLAGS="$(CFLAGS)" PKG_CONFIG=$(PKG_CONFIG) ./configure \
		--host=$(TUPLE) --prefix=/app --libdir=/app/lib --disable-static --enable-shared \
		--disable-bsdtar --disable-bsdcat --disable-bsdcpio --disable-bsdunzip --disable-acl --disable-xattr \
		--without-bz2lib --without-libb2 --without-iconv --without-lz4 --without-zstd --without-lzma \
		--without-cng --without-openssl --without-nettle --without-xml2 --without-expat --quiet
	$(ENV) $(MAKE) -C $(BUILD)/$(ARCHIVE) -s DESTDIR=$(DEP) install
	$(FIX_PC)
	touch $@

$(BUILD)/.gcr: $(BUILD)/.libarchive
	rm -rf $(BUILD)/$(GCR)
	$(call unpack,$(GCR).tar.xz,$(SHA_gcr))
	cd $(BUILD)/$(GCR) && $(ENV) $(MESON) b -Dgtk4=false -Dintrospection=false -Dvapi=false -Dgtk_doc=false \
		-Dssh_agent=false -Dsystemd=disabled -Dgpg_path=/usr/bin/gpg
	$(ENV) ninja -C $(BUILD)/$(GCR)/b
	$(ENV) DESTDIR=$(DEP) meson install -C $(BUILD)/$(GCR)/b --no-rebuild --quiet
	$(FIX_PC)
	touch $@

$(BUILD)/.portal: $(BUILD)/.gcr
	rm -rf $(BUILD)/$(PORTAL)
	$(call unpack,$(PORTAL).tar.xz,$(SHA_portal))
	cd $(BUILD)/$(PORTAL) && $(ENV) $(MESON) b -Dbackend-gtk4=enabled -Dbackend-gtk3=disabled \
		-Dbackend-qt5=disabled -Dbackend-qt6=disabled -Dintrospection=false -Dvapi=false -Ddocs=false -Dtests=false
	$(ENV) ninja -C $(BUILD)/$(PORTAL)/b
	$(ENV) DESTDIR=$(DEP) meson install -C $(BUILD)/$(PORTAL)/b --no-rebuild --quiet
	$(FIX_PC)
	touch $@

# The desktop's settings schemas (GNOME Web and GTK read a few of them), and
# from iso-codes only the lists of language and country names.
$(BUILD)/.data: $(BUILD)/.portal
	rm -rf $(BUILD)/$(SCHEMAS) $(BUILD)/$(ISO)
	$(call unpack,$(SCHEMAS).tar.xz,$(SHA_schemas))
	$(call unpack,iso-codes_4.20.1.orig.tar.xz,$(SHA_iso))
	cd $(BUILD)/$(SCHEMAS) && $(ENV) $(MESON) b -Dintrospection=false
	$(ENV) ninja -C $(BUILD)/$(SCHEMAS)/b
	$(ENV) DESTDIR=$(DEP) meson install -C $(BUILD)/$(SCHEMAS)/b --no-rebuild --quiet
	$(FIX_PC)
	mkdir -p $(DEP)/app/share/xml/iso-codes
	cd $(BUILD)/$(ISO) && for d in iso_639-2:iso_639 iso_639-3:iso_639_3 iso_3166-1:iso_3166; do \
		python3 scripts/xml_from_json.py $${d%%:*} data $(DEP)/app/share/xml/iso-codes/$${d##*:}.xml || exit 1; done
	printf 'prefix=/app\nName: iso-codes\nDescription: ISO language and country names\nVersion: 4.20.1\n' \
		> $(DEP)/app/share/pkgconfig/iso-codes.pc
	touch $@

$(BUILD)/.epiphany: $(BUILD)/.data $(wildcard patches/*.patch) $(wildcard ui/*.ui) $(wildcard icons/*.svg)
	@test -f ui/page-menu-button.ui || { echo "ui/ is empty: run make-ui.sh"; exit 1; }
	rm -rf $(BUILD)/$(EPHY)
	$(call unpack,$(EPHY).tar.xz,$(SHA_epiphany))
	for p in patches/*.patch; do patch -d $(BUILD)/$(EPHY) -p1 < $$p || exit 1; done
	cp ui/*.ui $(BUILD)/$(EPHY)/src/resources/gtk/
	# the icons GTK does not have built in go next to GNOME Web's own
	cp icons/*.svg $(BUILD)/$(EPHY)/src/resources/
	for i in $(notdir $(wildcard icons/*.svg)); do \
		sed -i "s|^  <gresource prefix=\"/org/gnome/Epiphany/icons\">|&\n    <file compressed=\"true\" alias=\"scalable/actions/$$i\">$$i</file>|" \
			$(BUILD)/$(EPHY)/src/resources/epiphany.gresource.xml || exit 1; done
	# our app id, so the shell, the installer and the user's data see one app;
	# not built or run: the help pages (need a viewer), the tests, the desktop's
	# icon and app caches
	cd $(BUILD)/$(EPHY) && \
		sed -i "s/^application_id = .*/application_id = '$(APP_ID)'/; s/^r = run_command.*/distributor_name = 'TantraOS'/; \
			/^if r.returncode/,/^endif/d; /^subdir('help')/d; /^subdir('tests')/d; \
			/^gnome.post_install(/,/^)/d" meson.build && \
		sed -i "/^blueprints = custom_target/,/^)/d; /dependencies: blueprints,/d" src/meson.build && \
		cp data/icons/hicolor/scalable/apps/org.gnome.Epiphany.svg data/icons/hicolor/scalable/apps/$(APP_ID).svg
	cd $(BUILD)/$(EPHY) && $(ENV) $(MESON) b -Dunit_tests=disabled -Dman-pages=disabled \
		-Dc_args="$(CFLAGS) -Wno-declaration-after-statement -I$(TOP)/sdk/include"
	touch $@

stage: $(BUILD)/.epiphany
	$(ENV) ninja -C $(BUILD)/$(EPHY)/b
	rm -rf $(BUILD)/dest $(ROOT)
	$(ENV) DESTDIR=$(BUILD)/dest meson install -C $(BUILD)/$(EPHY)/b --no-rebuild --quiet
	mv $(BUILD)/dest/app $(ROOT)
	# for GNOME Shell, software centres and developers, not needed on the phone;
	# no translations: TantraOS is in English only so far
	cd $(ROOT) && rm -rf share/metainfo share/gnome-shell share/dbus-1 share/man share/help share/locale \
		libexec/epiphany-search-provider libexec/epiphany-webapp-provider share/applications/*
	# its own libraries and data
	mkdir -p $(ROOT)/lib $(ROOT)/share/xml
	cp -P $(DEP)/app/lib/lib*.so.* $(ROOT)/lib/
	cp -r $(DEP)/app/share/xml/iso-codes $(ROOT)/share/xml/
	cp -r mime $(ROOT)/share/
	cp $(DEP)/app/share/glib-2.0/schemas/*.xml $(ROOT)/share/glib-2.0/schemas/
	$(HOSTDIR)/bin/$(TUPLE)-strip --strip-unneeded $(ROOT)/lib/lib*.so.*
	# settings: the phone's defaults, compiled where GLib finds them
	cp tantraos.gschema.override $(ROOT)/share/glib-2.0/schemas/90_tantraos.gschema.override
	$(ENV) glib-compile-schemas --strict $(ROOT)/share/glib-2.0/schemas
	install -D -m 0644 $(APP_ID).desktop $(ROOT)/share/applications/$(APP_ID).desktop

.PHONY: stage
