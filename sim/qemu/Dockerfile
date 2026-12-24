# Build and run environment for Espressif's QEMU fork with the CGDN1 board models.
# The source tree and build output live in a mounted cache directory, so rebuilding
# after a change to the overlay is an incremental `ninja` run, not a fresh image.
FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential ninja-build pkg-config python3 python3-venv python3-pip \
        git ca-certificates flex bison \
        libglib2.0-dev libpixman-1-dev libgcrypt20-dev libslirp-dev zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /cache
