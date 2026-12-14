#!/bin/bash
# Put the license texts a binary package of brow6el has to carry into DEST:
#
#   DEST/LICENSE                      brow6el's own license (MIT)
#   DEST/licenses/README.txt          index of everything below
#   DEST/licenses/CEF-LICENSE.txt     CEF (BSD 3-Clause)
#   DEST/licenses/CEF-CREDITS.html    Chromium and the third-party code in CEF
#   DEST/licenses/<name>/...          one directory per other component
#
# Pass every library the package copies from the build system (libsixel, and
# whatever else it bundles) as LIBRARY. Its license is looked up through the
# package manager that installed it: dpkg, rpm, pacman or Homebrew. If one can't
# be found the script fails, so a package never ships without its notices.
#
# For a library built from source and linked in statically, pass
# --component NAME DIR instead: the files in DIR are its license texts.
#
# Usage: tools/collect_licenses.sh [--cef-root DIR] [--component NAME DIR]...
#            DEST [LIBRARY ...]
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CEF_ROOT="$REPO_DIR/cef_binary"

die() {
    echo "collect_licenses: $*" >&2
    exit 1
}

COMPONENT_NAMES=()
COMPONENT_DIRS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --cef-root)
            CEF_ROOT="$2"
            shift 2
            ;;
        --component)
            [ -d "$3" ] || die "$3 not found"
            COMPONENT_NAMES+=("$2")
            COMPONENT_DIRS+=("$3")
            shift 3
            ;;
        *)
            break
            ;;
    esac
done
if [ $# -lt 1 ]; then
    echo "Usage: $0 [--cef-root DIR] [--component NAME DIR]... DEST [LIBRARY ...]" >&2
    exit 2
fi
DEST="$1"
shift

for f in "$REPO_DIR/LICENSE" "$CEF_ROOT/LICENSE.txt" "$CEF_ROOT/CREDITS.html"; do
    [ -f "$f" ] || die "$f not found"
done

LIC_DIR="$DEST/licenses"
mkdir -p "$LIC_DIR"
cp "$REPO_DIR/LICENSE" "$DEST/LICENSE"
cp "$CEF_ROOT/LICENSE.txt" "$LIC_DIR/CEF-LICENSE.txt"
cp "$CEF_ROOT/CREDITS.html" "$LIC_DIR/CEF-CREDITS.html"

# The version block of CEF's README.txt: CEF and Chromium versions, with the
# repositories and commits they were built from.
CEF_VERSIONS="$(awk '
    /^CEF Version:/ { on = 1 }
    on { print ($0 == "" ? "" : "    " $0) }
    on && /^Chromium URL:/ { getline; print "    " $0; exit }
' "$CEF_ROOT/README.txt" 2>/dev/null || true)"
[ -n "$CEF_VERSIONS" ] || CEF_VERSIONS="    (see README.txt of the CEF binary distribution)"

# Print the name of the package that installed $1, then its license files, one
# per line. Print nothing if no package manager knows the file.
license_files() {
    local lib="$1" real p out pkg keg
    real="$(readlink -f "$lib")"

    if command -v dpkg-query >/dev/null 2>&1; then
        # With merged /usr, dpkg may know the file under /lib or /usr/lib.
        for p in "$lib" "$real" "/usr${lib#/usr}" "${lib#/usr}" "/usr${real#/usr}" "${real#/usr}"; do
            out="$(dpkg-query -S "$p" 2>/dev/null | head -n1)" && [ -n "$out" ] && break
        done
        if [ -n "${out:-}" ]; then
            pkg="${out%%: *}"   # "libsixel1:amd64: /usr/lib/..." -> "libsixel1:amd64"
            pkg="${pkg%%,*}"    # first of several owners
            pkg="${pkg%%:*}"    # drop the architecture
            echo "$pkg"
            [ -f "/usr/share/doc/$pkg/copyright" ] && echo "/usr/share/doc/$pkg/copyright"
            return 0
        fi
    fi

    if command -v rpm >/dev/null 2>&1 && pkg="$(rpm -qf --qf '%{NAME}\n' "$real" 2>/dev/null | head -n1)"; then
        echo "$pkg"
        rpm -qL "$pkg" 2>/dev/null | while read -r p; do [ -f "$p" ] && echo "$p"; done
        return 0
    fi

    if command -v pacman >/dev/null 2>&1 && pkg="$(pacman -Qqo "$real" 2>/dev/null | head -n1)"; then
        echo "$pkg"
        [ -d "/usr/share/licenses/$pkg" ] && find "/usr/share/licenses/$pkg" -type f
        return 0
    fi

    case "$real" in
        */Cellar/*/*)
            # Homebrew keeps a formula's license files at the top of its keg:
            # .../Cellar/<formula>/<version>/LICENSE
            keg="${real%%/Cellar/*}/Cellar/$(echo "${real#*/Cellar/}" | cut -d/ -f1-2)"
            basename "$(dirname "$keg")"
            find "$keg" -maxdepth 1 -type f \( -iname 'LICEN[CS]E*' -o -iname 'COPYING*' \
                -o -iname 'COPYRIGHT*' -o -iname 'NOTICE*' \) | sort
            return 0
            ;;
    esac
}

COMPONENT_INDEX=""
i=0
while [ $i -lt ${#COMPONENT_NAMES[@]} ]; do
    name="${COMPONENT_NAMES[$i]}"
    mkdir -p "$LIC_DIR/$name"
    cp "${COMPONENT_DIRS[$i]}"/* "$LIC_DIR/$name/"
    COMPONENT_INDEX+="  $name: $name/"$'\n'
    i=$((i + 1))
done

LIB_INDEX=""
MISSING=()
for lib in "$@"; do
    [ -e "$lib" ] || die "$lib not found"
    files=()
    while IFS= read -r line; do files+=("$line"); done < <(license_files "$lib")
    if [ ${#files[@]} -lt 2 ]; then
        MISSING+=("$lib${files[0]:+ (package ${files[0]})}")
        continue
    fi
    pkg="${files[0]}"
    mkdir -p "$LIC_DIR/$pkg"
    for f in "${files[@]:1}"; do
        cp "$f" "$LIC_DIR/$pkg/"
    done
    LIB_INDEX+="  $(basename "$lib") (package $pkg): $pkg/"$'\n'
done

if [ ${#MISSING[@]} -gt 0 ]; then
    echo "collect_licenses: no license file found for:" >&2
    printf '  %s\n' "${MISSING[@]}" >&2
    die "copy their license texts into $LIC_DIR by hand, or stop bundling them"
fi

{
    cat <<EOF
Third-party software in brow6el
===============================

brow6el itself is released under the MIT License: see ../LICENSE.
This package also contains software by others, under their own licenses.
The files named below are in this directory.

Chromium Embedded Framework (CEF): BSD 3-Clause License
  CEF-LICENSE.txt

Chromium and the third-party code built into CEF: various licenses, mostly
BSD, MIT and Apache 2.0, some LGPL and MPL
  CEF-CREDITS.html

  The source code of CEF and Chromium, including the LGPL components such as
  FFmpeg, is available from these repositories, at these commits:

$CEF_VERSIONS
EOF
    if [ -n "$COMPONENT_INDEX" ]; then
        printf '\nLibraries built from source and linked into brow6el:\n'
        printf '%s' "$COMPONENT_INDEX"
    fi
    if [ -n "$LIB_INDEX" ]; then
        printf '\nLibraries copied from the system the package was built on:\n'
        printf '%s' "$LIB_INDEX"
    fi
} > "$LIC_DIR/README.txt"

echo "License texts collected in $DEST"
