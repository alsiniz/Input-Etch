FROM rust:1.94-slim-bookworm
RUN apt-get update && apt-get install -y --no-install-recommends \
    binutils ca-certificates curl desktop-file-utils file g++ git libudev-dev pkgconf \
    python3 qt6-base-dev qt6-wayland squashfs-tools \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
