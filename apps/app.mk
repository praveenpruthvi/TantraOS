# Build rules for a TantraOS app, included by each app's Makefile.
#
# An app's Makefile sets, then includes this file:
#   APP_ID       reverse-DNS id; <APP_ID>.desktop sits next to the Makefile
#   APP_NAME     the name shown in the installer
#   APP_VERSION  dot-separated numbers; raise it for every release
#   BIN          the program's name (installed as /app/bin/BIN)
#   SRCS         its C sources
#   PKGS         pkg-config modules it uses (libadwaita-1 is always added)
#   LIBS         extra linker flags (optional)
# or, for an app with its own build system, sets STAGE_RULE to a target that
# fills $(ROOT) (the files as they will appear under /app) and leaves out SRCS.
#
#   make SDK=../../out            the package: $(SDK)/apps/<id>-<version>-<arch>.tapp
#   make SDK=../../out-m02phone   the same for the phone (32-bit ARM)
#
# SDK is the output folder of a TantraOS build (make build): its host/ holds
# the cross compiler and the system's libraries and headers (sdk/README.md).
# KEY is the developer's Ed25519 key (tools/tapp.py genkey); the default is the
# development key in apps/keys, for builds of this tree.
APPS_TOP   := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
TOP        := $(abspath $(APPS_TOP)/..)
SDK        ?= $(TOP)/out
SDK        := $(abspath $(SDK))
HOSTDIR    := $(SDK)/host
CC         := $(firstword $(wildcard $(HOSTDIR)/bin/*-buildroot-linux-gnu*-gcc))
PKG_CONFIG := $(HOSTDIR)/bin/pkg-config
ARCH       := $(if $(findstring aarch64,$(notdir $(CC))),aarch64,arm)
KEY        ?= $(APPS_TOP)/keys/dev.key.pem
CFLAGS     ?= -Os -g0
BUILD      := $(SDK)/apps-build/$(APP_ID)
ROOT       := $(BUILD)/root
PKGDIR     ?= $(SDK)/apps
PACKAGE    := $(PKGDIR)/$(APP_ID)-$(APP_VERSION)-$(ARCH).tapp
TAPP       := python3 $(TOP)/tools/tapp.py

ifeq ($(CC),)
$(error no TantraOS SDK in $(SDK): build the system first (make build), or pass SDK=)
endif

PKGS += libadwaita-1
APP_CFLAGS = $(shell $(PKG_CONFIG) --cflags $(PKGS))
APP_LIBS   = $(shell $(PKG_CONFIG) --libs $(PKGS))

# An app whose libraries this TantraOS leaves out (the phone has no GStreamer
# yet) is skipped, not failed, so "make -C apps" builds what the system can run.
MISSING := $(strip $(foreach p,$(PKGS),$(if $(shell $(PKG_CONFIG) --exists $(p) && echo y),,$(p))))
ifneq ($(MISSING),)
all:
	@echo "$(APP_ID): skipped, this TantraOS has no $(MISSING)"
else
all: $(PACKAGE)
endif

ifneq ($(SRCS),)
STAGE_RULE := $(BUILD)/stage.stamp
$(BUILD)/$(BIN): $(SRCS) $(MAKEFILE_LIST)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Wall -Wextra $(APP_CFLAGS) -o $@ $(SRCS) $(APP_LIBS) $(LIBS)

$(BUILD)/stage.stamp: $(BUILD)/$(BIN) $(APP_ID).desktop
	rm -rf $(ROOT)
	install -D -m 0755 $(BUILD)/$(BIN) $(ROOT)/bin/$(BIN)
	install -D -m 0644 $(APP_ID).desktop $(ROOT)/share/applications/$(APP_ID).desktop
	touch $@
endif

$(PACKAGE): $(STAGE_RULE) $(KEY)
	@mkdir -p $(PKGDIR)
	rm -f $(PKGDIR)/$(APP_ID)-*-$(ARCH).tapp
	$(TAPP) pack --id $(APP_ID) --name "$(APP_NAME)" --version $(APP_VERSION) --arch $(ARCH) \
		--key $(KEY) $(ROOT) $@

clean:
	rm -rf $(BUILD) $(PACKAGE)

.PHONY: all clean
