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
# 8 jobs still went over 18 GB in WebKitGTK; 5 fit.
# Override on the command line, e.g. make build BUILD_MEM=24g BUILD_JOBS=12.
BUILD_MEM  ?= 18g
BUILD_CPUS ?= 12
BUILD_JOBS ?= 5
LIMITS     := --memory=$(BUILD_MEM) --memory-swap=$(BUILD_MEM) --cpus=$(BUILD_CPUS) --cpu-shares=256
DOCKER     := docker run --rm -i $(TTY) $(LIMITS) -u $$(id -u):$$(id -g) -v $(CURDIR):/work -w /work -e HOME=/tmp $(IMG)
BR         := dl/buildroot-$(BR_VERSION)
MAKE_BR    := make -C $(BR) O=/work/out BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg BR2_JLEVEL=$(BUILD_JOBS)

.PHONY: docker-build fetch defconfig build menuconfig shell run run-128 update-server test spike spike-build spike-measure fw-inspect help
help:
	@echo "targets: docker-build fetch defconfig build test run run-128 update-server menuconfig shell spike"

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

build: defconfig
	$(DOCKER) $(MAKE_BR)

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
