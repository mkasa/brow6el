#!/bin/bash
# Build the release package of brow6el for this OS and CPU: a tarball that
# Homebrew (macOS, mkasa/tap/brow6el) and mise (Linux, github:mkasa/brow6el)
# install as it is.
#
#   brow6el-<os>-<arch>/
#     bin/brow6el              launcher
#     bin/brow6el-open         opens web pages in brow6el in a tmux pane
#     libexec/brow6el.app/     macOS: the app bundle
#     libexec/brow6el/         Linux: the executable and CEF's files
#     share/doc/brow6el/       LICENSE and licenses/
#
# <os> is darwin or linux, <arch> amd64 or arm64. libsixel is built from source
# and linked statically, so the package needs no libsixel on the system.
# Run ./download_cef.sh first.
#
# Usage: tools/package_release.sh OUTDIR [VERSION]
set -euo pipefail

die() {
    echo "package_release: $*" >&2
    exit 1
}

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "Usage: $0 OUTDIR [VERSION]" >&2
    exit 2
fi
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mkdir -p "$1"
OUTDIR="$(cd "$1" && pwd)"
VERSION="${2:-}"

case "$(uname -s)" in
    Darwin) OS=darwin; JOBS="$(sysctl -n hw.logicalcpu)" ;;
    Linux) OS=linux; JOBS="$(nproc)" ;;
    *) die "unsupported OS: $(uname -s)" ;;
esac
case "$(uname -m)" in
    x86_64|amd64) ARCH=amd64; CEF_ARCH=x86_64 ;;
    arm64|aarch64) ARCH=arm64; CEF_ARCH=arm64 ;;
    *) die "unsupported CPU: $(uname -m)" ;;
esac

CEF_ROOT="$REPO_DIR/cef_binary"
[ -f "$CEF_ROOT/build/libcef_dll_wrapper/libcef_dll_wrapper.a" ] ||
    die "CEF wrapper not built: run ./download_cef.sh first"

NAME="brow6el-$OS-$ARCH"
WORK="$REPO_DIR/build-release"
BUILD="$WORK/cmake"
SIXEL_PREFIX="$WORK/libsixel"
STAGE="$WORK/$NAME"

# --- Build -----------------------------------------------------------------

"$REPO_DIR/tools/build_libsixel.sh" "$SIXEL_PREFIX"

CMAKE_ARGS=(-DCMAKE_BUILD_TYPE=Release "-DPROJECT_ARCH=$CEF_ARCH")
if [ -n "$VERSION" ]; then
    CMAKE_ARGS+=("-DBROW6EL_VERSION_OVERRIDE=$VERSION")
fi
rm -rf "$BUILD"
PKG_CONFIG_PATH="$SIXEL_PREFIX/lib/pkgconfig" \
    cmake -S "$REPO_DIR" -B "$BUILD" "${CMAKE_ARGS[@]}"
cmake --build "$BUILD" -j "$JOBS"

# The binary must not load any library from Homebrew or a libsixel from the
# system.
if [ "$OS" = darwin ]; then
    EXE="$BUILD/brow6el.app/Contents/MacOS/brow6el"
    if otool -L "$EXE" | tail -n +2 | grep -E 'sixel|/opt/homebrew|/usr/local'; then
        die "$EXE links libraries that are not on every Mac (above)"
    fi
else
    EXE="$BUILD/brow6el"
    if readelf -d "$EXE" | grep -E 'NEEDED.*sixel'; then
        die "$EXE links libsixel dynamically"
    fi
fi

# --- Stage -----------------------------------------------------------------

rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/libexec"

if [ "$OS" = darwin ]; then
    ditto "$BUILD/brow6el.app" "$STAGE/libexec/brow6el.app"

    # Homebrew rewrites the install IDs of the libraries in a keg to its opt
    # path unless they start with @rpath (under preserve_rpath). Some dylibs in
    # the CEF framework have relative IDs ("./libvulkan.dylib"), and the new path
    # does not fit in their Mach-O headers. The framework and its dylibs are all
    # loaded by explicit path, so give them @rpath IDs and Homebrew leaves them
    # alone. Changing the ID breaks the signature: re-sign ad hoc. Work on the
    # files under Versions/A: install_name_tool would replace the framework's
    # top-level symlinks with copies.
    fw="$STAGE/libexec/brow6el.app/Contents/Frameworks/Chromium Embedded Framework.framework"
    set_rpath_id() {
        case "$(otool -D "$1" | sed -n 2p)" in
            @rpath/*) ;;
            *)
                install_name_tool -id "$2" "$1" 2>/dev/null
                codesign --force --sign - "$1"
                ;;
        esac
    }
    # The dylibs first: signing the framework seals the files in it.
    for lib in "$fw/Versions/A/Libraries/"*.dylib; do
        set_rpath_id "$lib" "@rpath/$(basename "$lib")"
    done
    set_rpath_id "$fw/Versions/A/Chromium Embedded Framework" \
        "@rpath/Chromium Embedded Framework.framework/Chromium Embedded Framework"
    [ -L "$fw/Chromium Embedded Framework" ] || die "$fw lost its symlinks"

    # shellcheck disable=SC2016 # expanded by the launcher, not here
    LAUNCH='exec "$root/libexec/brow6el.app/Contents/MacOS/brow6el" "$@"'
else
    dest="$STAGE/libexec/brow6el"
    mkdir -p "$dest"
    # All of CEF's run-time files, which change between CEF versions
    # (chrome-sandbox is left out: brow6el runs CEF without the sandbox), then
    # brow6el's own.
    for f in "$CEF_ROOT/Release/"* "$CEF_ROOT/Resources/"*; do
        case "$(basename "$f")" in
            chrome-sandbox) ;;
            *) cp -R "$f" "$dest/" ;;
        esac
    done
    cp "$BUILD/brow6el" "$BUILD"/*.js "$BUILD"/*.html "$dest/"
    cp -R "$BUILD/scripts" "$dest/"
    strip --strip-debug "$dest/libcef.so"

    # shellcheck disable=SC2016 # expanded by the launcher, not here
    LAUNCH='dir="$root/libexec/brow6el"
LD_LIBRARY_PATH="$dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
VK_ICD_FILENAMES="$dir/vk_swiftshader_icd.json" \
exec "$dir/brow6el" "$@"'
fi

cat > "$STAGE/bin/brow6el" <<EOF
#!/bin/sh
# Launcher for brow6el. Homebrew and mise put it on PATH, maybe as a symlink:
# follow links to find the package, then run the real executable.
self="\$0"
while [ -L "\$self" ]; do
    link="\$(readlink "\$self")"
    case "\$link" in
        /*) self="\$link" ;;
        *) self="\$(dirname "\$self")/\$link" ;;
    esac
done
root="\$(cd "\$(dirname "\$self")/.." && pwd)"
$LAUNCH
EOF
chmod 755 "$STAGE/bin/brow6el"
install -m 755 "$REPO_DIR/tools/brow6el-open" "$STAGE/bin/brow6el-open"

"$REPO_DIR/tools/collect_licenses.sh" \
    --component libsixel "$SIXEL_PREFIX/share/doc/libsixel" \
    "$STAGE/share/doc/brow6el"
if [ "$OS" = darwin ]; then
    # The app bundle carries its own copy (see CMakeLists.txt); add libsixel.
    "$REPO_DIR/tools/collect_licenses.sh" \
        --component libsixel "$SIXEL_PREFIX/share/doc/libsixel" \
        "$STAGE/libexec/brow6el.app/Contents/Resources"
fi

# --- Archive ---------------------------------------------------------------

TARBALL="$OUTDIR/$NAME.tar.gz"
if [ "$OS" = darwin ]; then
    # Leave out macOS metadata (._ files, extended attributes).
    COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs -czf "$TARBALL" -C "$WORK" "$NAME"
else
    tar -czf "$TARBALL" -C "$WORK" "$NAME"
fi

echo "Package: $TARBALL ($(du -h "$TARBALL" | cut -f1))"
"$STAGE/bin/brow6el" --version
