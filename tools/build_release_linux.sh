#!/bin/bash
# Build the Linux release package inside a fresh AlmaLinux 8 container, as the
# release workflow does. AlmaLinux 8 is binary compatible with RHEL 8, and
# building there keeps the glibc the binary needs low (2.28), so it runs on
# RHEL 8 and its rebuilds, Ubuntu 20.04, Debian 11 and newer. (CEF's
# libcef.so itself needs only glibc 2.25.)
#
# Usage (from the repository root, in the container):
#   tools/build_release_linux.sh OUTDIR [VERSION]
set -euo pipefail

# Build tools: CEF's headers need C++20, which the system's GCC 8 lacks, so
# use GCC Toolset 14. Its libstdc++ links the parts newer than GCC 8's
# statically, so the binary runs without the toolset. Then the libraries
# libcef.so links: the linker needs them to link brow6el against libcef.so.
# Users need the same ones (see README.md).
dnf install -y \
    gcc-toolset-14-gcc-c++ make cmake pkgconf-pkg-config \
    bzip2 curl diffutils findutils git gzip tar \
    libX11-devel zlib-devel \
    alsa-lib at-spi2-atk at-spi2-core atk cairo cups-libs dbus-libs expat \
    glib2 libdrm libxcb libxkbcommon libXcomposite libXdamage libXext \
    libXfixes libXrandr mesa-libgbm nspr nss nss-util pango systemd-libs
# The enable script reads variables that may be unset.
set +u
# shellcheck disable=SC1091
source /opt/rh/gcc-toolset-14/enable
set -u

# The checkout belongs to another user; let git describe read it.
git config --global --add safe.directory "$PWD"

if [ ! -f cef_binary/build/libcef_dll_wrapper/libcef_dll_wrapper.a ]; then
    ./download_cef.sh
fi
tools/package_release.sh "$@"
