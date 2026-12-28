# TantraOS top-level Makefile. Builds run inside Docker for reproducibility.
BR_VERSION ?= 2026.08.2
DEFCONFIG  ?= tantraos_qemu_arm64_defconfig
IMG        := tantraos-builder
# -t only when run from a terminal, so CI (no TTY) works too
TTY        := $(shell [ -t 0 ] && echo -t)
# Limits for the build container, so a build cannot take the desktop down:
# WebKitGTK's C++ needs up to 3-4 GB per compile job, and 21 jobs (Buildroot's
# default on 20 cores) ran a 30 GB PC out of memory, which then killed the
# browser and the editor. With a cap and no swap, the kernel kills a compiler
# inside the container instead, and the build can be resumed with fewer jobs.
# 8 jobs still went over 18 GB in WebKitGTK; 5 fit. The default leaves room for
# the desktop (an editor's code indexer alone can take several GB); a build that
# compiles WebKitGTK from scratch needs BUILD_MEM=18g BUILD_JOBS=5.
# Override on the command line, e.g. make build BUILD_MEM=18g BUILD_JOBS=5.
BUILD_MEM  ?= 12g
BUILD_CPUS ?= 8
BUILD_JOBS ?= 4
LIMITS     := --memory=$(BUILD_MEM) --memory-swap=$(BUILD_MEM) --cpus=$(BUILD_CPUS) --cpu-shares=256
DOCKER     := docker run --rm -i $(TTY) $(LIMITS) -u $$(id -u):$$(id -g) -v $(CURDIR):/work -w /work -e HOME=/tmp $(IMG)
BR         := dl/buildroot-$(BR_VERSION)
MAKE_BR    := make -C $(BR) O=/work/out BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg BR2_JLEVEL=$(BUILD_JOBS)
# Apps are built apart from the system, against the SDK a system build leaves
# in its output (apps/README.md): small, so a small container
APPS_SDK   ?= out
APPS_LIMITS := --memory=4g --memory-swap=4g --cpus=4 --cpu-shares=256
APPS_DOCKER := docker run --rm -i $(TTY) $(APPS_LIMITS) -u $$(id -u):$$(id -g) -v $(CURDIR):/work -w /work -e HOME=/tmp $(IMG)

.PHONY: docker-build fetch defconfig build debian-base image apps app app-install menuconfig shell run run-128 update-server test test-appinstall spike spike-build spike-measure fw-inspect help
help:
	@echo "targets: docker-build fetch defconfig build image apps app app-install test test-appinstall run run-128 update-server menuconfig shell spike"

docker-build:
	docker build --build-arg UID=$$(id -u) -t $(IMG) docker

fetch:
	@mkdir -p dl/pkg
	@test -d $(BR) || (cd dl && curl -fLO https://buildroot.org/downloads/buildroot-$(BR_VERSION).tar.gz && tar xf buildroot-$(BR_VERSION).tar.gz)
	@# Our changes to Buildroot itself (buildroot/br-patches), each applied once
	@for p in buildroot/br-patches/*.patch; do \
		s=$(BR)/.tantraos-$$(basename $$p .patch); test -e $$s && continue; \
		echo "applying $$p"; patch -d $(BR) -p1 --forward < $$p && touch $$s || exit 1; \
	done

defconfig: fetch
	$(DOCKER) tools/br-reconfigure.sh $(MAKE_BR) $(DEFCONFIG)

# The system, then the app packages it comes with (built against the system's
# own SDK), then the image again with them: the second pass only repacks.
build: defconfig
	@test -f dl/debian/tantraos-debian-arm64.tar.xz || $(MAKE) debian-base
	@test -f dl/fonts/NotoColorEmoji.ttf || tools/get-fonts.sh
	$(DOCKER) $(MAKE_BR)
	$(MAKE) apps
	$(MAKE) image

# The Debian system of developer mode (docs/linux-computer.md) for QEMU. Runs on
# the host: it uses Docker and qemu-system-aarch64. Delete dl/debian/debs-*.tar
# first to fetch newer packages.
debian-base: defconfig
	$(DOCKER) $(MAKE_BR) linux
	tools/build-debian-base.sh arm64 out/images/Image

# Repacks the image (new app packages, overlay changes) without rebuilding packages
image:
	$(DOCKER) $(MAKE_BR)

# Every app package (out/apps/*.tapp), or one: make app APP=notes.
# APPS_SDK=out-m02phone builds them for the phone.
apps:
	$(APPS_DOCKER) make -C apps SDK=/work/$(APPS_SDK)

app:
	@test -n "$(APP)" || { echo "usage: make app APP=<folder in apps/>"; exit 2; }
	$(APPS_DOCKER) make -C apps/$(APP) SDK=/work/$(APPS_SDK)

# Builds an app and installs it on a phone over its USB console (development
# images): make app-install APP=notes APPS_SDK=out-m02phone [PHONE_TTY=/dev/ttyACM0]
PHONE_TTY ?= /dev/ttyACM0
app-install: app
	python3 tools/tapp-install.py --tty $(PHONE_TTY) \
		$(APPS_SDK)/apps/$$(sed -n 's/^APP_ID *:= *//p' apps/$(APP)/Makefile)-*.tapp

# The app installer's own tests, on this PC, not in the container: they run it
# as a fake root in a user namespace, which Docker does not allow. Needs gcc,
# openssl and unshare on the PC, and a system build's out/host (no image).
test-appinstall:
	make -C userspace/appinstall test-host HOST=$(CURDIR)/$(APPS_SDK)/host

menuconfig:
	$(DOCKER) $(MAKE_BR) menuconfig

shell:
	$(DOCKER) bash

run:
	tools/run-qemu.sh 64

run-128:
	tools/run-qemu.sh 128

# Offer the last build as an update to running QEMU phones (Settings > System
# update): they look at http://10.0.2.2:8000/, which is this host.
update-server:
	cd out/images/update && python3 -m http.server 8000

# Boot the built image headless in the build container and run boot + UI checks.
# Results (log, screenshots, summary) go to out/test-results/.
test:
	$(DOCKER) python3 tools/test-image.py

# D2 toolkit spike (PLAN.md M1.9): the product image plus GTK 4, Qt 6 Quick and
# LVGL, built in out-spike/ (a copy of out/, so nothing is rebuilt from scratch
# and the product image is untouched), then measured in QEMU. Inside the
# container out-spike/ is mounted as /work/out and out/ as /work/product-out.
SPIKE_DOCKER := docker run --rm -i $(TTY) -u $$(id -u):$$(id -g) -v $(CURDIR):/work \
	-v $(CURDIR)/out-spike:/work/out -v $(CURDIR)/out:/work/product-out:ro -w /work -e HOME=/tmp $(IMG)

spike: spike-build spike-measure

spike-build:
	@test -d out-spike || cp -a --reflink=auto out out-spike
	$(SPIKE_DOCKER) tools/d2-spike/build.sh

spike-measure:
	$(SPIKE_DOCKER) python3 tools/d2-spike/measure.py

# Read Samsung stock firmware for a device port (device code lives on
# device/<name> branches). Nothing is flashed. FW: the AP (and optionally BL)
# .tar.md5 files, inside this tree.
FW_OUT ?= out/fw
fw-inspect:
	@test -n "$(FW)" || (echo 'usage: make fw-inspect FW="dl/fw/AP_....tar.md5 dl/fw/BL_....tar.md5"' && exit 1)
	$(DOCKER) python3 tools/samsung-fw.py $(FW) $(FW_OUT)

# Galaxy M02 QEMU stand-in (device/samsung-m02 branch): 32-bit TantraOS on
# Samsung's 4.14 kernel. Needs Kernel.tar.gz in dl/m02-src (see
# device/samsung-m02/README.md).
MAKE_BR_M02 := make -C $(BR) O=/work/out-m02 BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg
.PHONY: m02-build m02-run m02-phone-kernel m02-phone-build m02-firmware
m02-build: fetch
	@test -f dl/m02-src/Kernel.tar.gz || (echo "missing dl/m02-src/Kernel.tar.gz: see device/samsung-m02/README.md" && exit 1)
	$(DOCKER) $(MAKE_BR_M02) tantraos_qemu_arm_m02_defconfig
	$(DOCKER) $(MAKE_BR_M02)

m02-run:
	tools/run-qemu-m02.sh

# The phone's own kernel (a02_defconfig + TantraOS options), with the
# toolchain from m02-build. The source must be unpacked with the patches
# applied in dl/m02-src/kernel (see device/samsung-m02/README.md).
m02-phone-kernel:
	$(DOCKER) device/samsung-m02/build-kernel.sh

# The whole phone image (tantraos_m02_defconfig): out-m02phone/images/flash
# has boot.img, super.img, vbmeta.img and FLASHING.txt.
MAKE_BR_M02PHONE := make -C $(BR) O=/work/out-m02phone BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg
m02-phone-build: fetch
	@test -f dl/m02-src/Kernel.tar.gz || (echo "missing dl/m02-src/Kernel.tar.gz: see device/samsung-m02/README.md" && exit 1)
	@test -f dl/fw/m02-firmware/WIFI_RAM_CODE_6755 || (echo "missing the Wi-Fi firmware: run make m02-firmware (see device/samsung-m02/README.md)" && exit 1)
	@test -f dl/debian/tantraos-debian-armhf.tar.xz || tools/build-debian-base.sh armhf out-m02/images/zImage
	$(DOCKER) $(MAKE_BR_M02PHONE) tantraos_m02_defconfig
	$(DOCKER) $(MAKE_BR_M02PHONE)

# MediaTek's Wi-Fi firmware from the user's stock firmware (dl/fw/m02) into
# dl/fw/m02-firmware, not in git. Uses lz4 and debugfs from an earlier build.
m02-firmware:
	$(DOCKER) device/samsung-m02/extract-firmware.sh

