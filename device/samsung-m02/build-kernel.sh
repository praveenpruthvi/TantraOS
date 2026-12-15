#!/bin/sh
# Build the Galaxy M02 kernel (run inside the build container, after
# `make m02-build` has built the toolchain): Samsung's source in
# dl/m02-src/kernel with kernel-patches/ applied, a02_defconfig, the TantraOS
# options for 4.14 and the phone's own fragment. Output: out-m02/kphone.
set -e
cd /work/dl/m02-src/kernel
O=/work/out-m02/kphone
X="ARCH=arm CROSS_COMPILE=/work/out-m02/host/bin/arm-buildroot-linux-gnueabihf- O=$O"
mkdir -p $O
make $X a02_defconfig >/dev/null
ARCH=arm scripts/kconfig/merge_config.sh -m -O $O $O/.config \
	/work/buildroot/board/qemu-arm-m02/tantraos-4.14.fragment \
	/work/buildroot/board/samsung-m02/linux.fragment >/dev/null
make $X olddefconfig >/dev/null
make $X -j"$(nproc)" zImage dtbs
python3 /work/tools/check-kernel-config.py $O/.config \
	/work/buildroot/board/qemu-arm-m02/tantraos-4.14.fragment \
	/work/buildroot/board/samsung-m02/linux.fragment
