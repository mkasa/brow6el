#!/bin/bash
# Build the Linux release package inside a fresh Ubuntu 22.04 container, as the
# release workflow does. Building on an old distribution keeps the glibc the
# binary needs low (2.35), so it runs on Ubuntu 22.04, Debian 12 and newer.
#
# Usage (from the repository root, in the container):
#   tools/build_release_linux.sh OUTDIR [VERSION]
set -euo pipefail

export DEBIAN_FRONTEND=noninteractive
apt-get update
# Build tools, then the libraries libcef.so links: the linker needs them to
# link brow6el against libcef.so. Users need the same ones (see README.md).
apt-get install -y --no-install-recommends \
    build-essential cmake pkg-config curl ca-certificates bzip2 git \
    libx11-dev zlib1g-dev \
    libasound2 libatk-bridge2.0-0 libatk1.0-0 libatspi2.0-0 libcairo2 \
    libcups2 libdbus-1-3 libexpat1 libgbm1 libglib2.0-0 libnspr4 libnss3 \
    libpango-1.0-0 libudev1 libxcb1 libxcomposite1 libxdamage1 libxext6 \
    libxfixes3 libxkbcommon0 libxrandr2

# The checkout belongs to another user; let git describe read it.
git config --global --add safe.directory "$PWD"

if [ ! -f cef_binary/build/libcef_dll_wrapper/libcef_dll_wrapper.a ]; then
    ./download_cef.sh
fi
tools/package_release.sh "$@"
