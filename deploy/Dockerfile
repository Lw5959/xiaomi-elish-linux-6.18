# Xiaomi Pad 5 Pro (elish) Linux 6.18.32 内核编译容器 (ARM64 Linux)
ARG BASE_IMAGE=debian:trixie-slim
FROM ${BASE_IMAGE}

ARG APT_MIRROR=""
ENV DEBIAN_FRONTEND=noninteractive

RUN if [ -n "${APT_MIRROR}" ] && [ -f /etc/apt/sources.list.d/debian.sources ]; then \
      sed -i "s|https\?://deb.debian.org|${APT_MIRROR}|g" /etc/apt/sources.list.d/debian.sources; \
    fi && \
    apt-get update && apt-get install -y --no-install-recommends \
    bc \
    bison \
    ca-certificates \
    cpio \
    curl \
    device-tree-compiler \
    flex \
    g++ \
    gcc \
    kmod \
    libelf-dev \
    libssl-dev \
    openssl \
    lz4 \
    make \
    patch \
    python3 \
    rsync \
    xz-utils \
    zstd \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /work
