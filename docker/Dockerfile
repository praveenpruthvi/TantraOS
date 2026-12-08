FROM debian:12-slim
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential gcc g++ make cmake patch perl python3 rsync bc bison flex file cpio unzip wget curl \
    ca-certificates git libssl-dev libncurses-dev libelf-dev xz-utils bzip2 gzip tar \
    qemu-system-arm qemu-utils zstd mtools dosfstools genext2fs e2fsprogs f2fs-tools erofs-utils \
    && apt-get clean
ARG UID=1000
RUN useradd -m -u ${UID} builder
USER builder
WORKDIR /work
