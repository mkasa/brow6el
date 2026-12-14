#!/bin/bash
# Build a static libsixel with no dependencies and install it into PREFIX, for
# release binaries that must run without Homebrew's or the distribution's
# libsixel. brow6el only encodes raw pixels, so the image loaders (libjpeg,
# libpng, gdk-pixbuf, gd) and libcurl are left out.
#
# Point pkg-config at PREFIX/lib/pkgconfig when configuring brow6el. The license
# texts go to PREFIX/share/doc/libsixel for tools/collect_licenses.sh.
#
# Usage: tools/build_libsixel.sh PREFIX
set -euo pipefail

VERSION="1.8.7-r2"
SHA256="9088475e5a1332f84b92ad46fd3c199ac56500c67f8a4054efccbc0db644bdba"
URL="https://github.com/saitoha/libsixel/releases/download/v${VERSION}/sixel-${VERSION}.tar.gz"

if [ $# -ne 1 ]; then
    echo "Usage: $0 PREFIX" >&2
    exit 2
fi
mkdir -p "$1"
PREFIX="$(cd "$1" && pwd)"

if [ -f "$PREFIX/lib/libsixel.a" ]; then
    echo "libsixel already built in $PREFIX"
    exit 0
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "Downloading libsixel $VERSION..."
curl -fsSL -o "$WORK/sixel.tar.gz" "$URL"
if command -v sha256sum >/dev/null 2>&1; then
    ACTUAL="$(sha256sum "$WORK/sixel.tar.gz" | awk '{print $1}')"
else
    ACTUAL="$(shasum -a 256 "$WORK/sixel.tar.gz" | awk '{print $1}')"
fi
if [ "$ACTUAL" != "$SHA256" ]; then
    echo "libsixel checksum mismatch: expected $SHA256, got $ACTUAL" >&2
    exit 1
fi
tar xzf "$WORK/sixel.tar.gz" -C "$WORK"

cd "$WORK/sixel-$VERSION"
if [ "$(uname -s)" = "Darwin" ]; then
    # Match CEF's minimum macOS (CEF_TARGET_SDK in cef_variables.cmake).
    export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-12.0}"
    JOBS="$(sysctl -n hw.logicalcpu)"
else
    JOBS="$(nproc)"
fi

./configure --prefix="$PREFIX" \
    --disable-shared --enable-static --with-pic \
    --without-libcurl --without-jpeg --without-png \
    --without-gd --without-gdk-pixbuf2 \
    --disable-img2sixel --disable-sixel2png --disable-python
make -j"$JOBS"
make install

mkdir -p "$PREFIX/share/doc/libsixel"
cp LICENSE* "$PREFIX/share/doc/libsixel/"

echo "libsixel $VERSION installed in $PREFIX"
