# TantraOS top-level Makefile. Builds run inside Docker for reproducibility.
BR_VERSION ?= 2026.08.2
DEFCONFIG  ?= tantraos_qemu_arm64_defconfig
IMG        := tantraos-builder
DOCKER     := docker run --rm -it -u $$(id -u):$$(id -g) -v $(CURDIR):/work -w /work -e HOME=/tmp $(IMG)
BR         := dl/buildroot-$(BR_VERSION)
MAKE_BR    := make -C $(BR) O=/work/out BR2_EXTERNAL=/work/buildroot BR2_DL_DIR=/work/dl/pkg

.PHONY: docker-build fetch defconfig build menuconfig shell run run-128 help
help:
	@echo "targets: docker-build fetch defconfig build run run-128 menuconfig shell"

docker-build:
	docker build --build-arg UID=$$(id -u) -t $(IMG) docker

fetch:
	@mkdir -p dl/pkg
	@test -d $(BR) || (cd dl && curl -fLO https://buildroot.org/downloads/buildroot-$(BR_VERSION).tar.gz && tar xf buildroot-$(BR_VERSION).tar.gz)

defconfig: fetch
	$(DOCKER) $(MAKE_BR) $(DEFCONFIG)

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
