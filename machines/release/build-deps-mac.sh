#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the libraries of the macOS kit binaries from source for one CPU,
# into PREFIX: glib, pixman, libslirp, SDL3 and sdl2-compat. build-mac.sh
# uses it for x86_64 (Intel Macs): the Homebrew of an Apple Silicon Mac
# has only arm64 libraries, and those need the newest macOS. Each library
# is built for macOS MINOS and up.
# The versions and sha256 sums are Homebrew's (2026-12-06). A PREFIX
# built before by this same script, for the same CPU and macOS, is used as
# it is.
# usage: build-deps-mac.sh arm64|x86_64 MINOS PREFIX
set -e
[ $# -eq 3 ] || { echo "usage: $0 arm64|x86_64 MINOS PREFIX" >&2; exit 1; }
A=$1 MINOS=$2
case $A in
arm64) cpu=aarch64 ;;
x86_64) cpu=x86_64 ;;
*) echo "usage: $0 arm64|x86_64 MINOS PREFIX" >&2; exit 1 ;;
esac
for t in meson ninja cmake pkg-config curl; do
    command -v $t >/dev/null || { echo "$t is needed: brew install $t" >&2; exit 1; }
done

SRCS="
https://download.gnome.org/sources/glib/2.90/glib-2.90.2.tar.xz edf473b4f5ee70a31d2410622ee605dc4a2c8c46dbc0ec53c9abbaf3960232fd
https://cairographics.org/releases/pixman-0.46.4.tar.gz d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c
https://gitlab.freedesktop.org/slirp/libslirp/-/archive/v4.9.8/libslirp-v4.9.8.tar.gz 8e6419aba575d9b35a188ae3c1f2c4ba5140469100823561122bd890e5b94bae
https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
https://github.com/libsdl-org/sdl2-compat/releases/download/release-2.32.74/sdl2-compat-2.32.74.tar.gz ec68abde77e2e459c8abc4f9587b8976b5d2a657b2bfda2fb3a079b0f8924588
"
stamp=$({ echo "$A $MINOS"; cat "$0"; } | shasum -a 256 | cut -c1-16)
if [ "$(cat "$3/stamp" 2>/dev/null)" = "$stamp" ]; then
    echo "deps: $3 is ready"
    exit 0
fi
rm -rf "$3"
mkdir -p "$3/src"
P=$(cd "$3" && pwd -P)
S=$P/src
# nothing from Homebrew: its libraries are arm64
export MACOSX_DEPLOYMENT_TARGET=$MINOS
export PKG_CONFIG_LIBDIR=$P/lib/pkgconfig PKG_CONFIG_PATH=
cat > "$P/cross.txt" <<EOF
[binaries]
c = ['clang', '-arch', '$A']
cpp = ['clang++', '-arch', '$A']
objc = ['clang', '-arch', '$A']
ar = 'ar'
strip = 'strip'
pkg-config = 'pkg-config'
[properties]
needs_exe_wrapper = false
# The SDK can be newer than MINOS: it has pipe2, but only macOS 27 does,
# and glib calls it without a check (a NULL call on older macOS).
has_function_pipe2 = false
[built-in options]
# a call to anything newer than MINOS without an @available check fails
c_args = ['-Werror=unguarded-availability-new']
objc_args = ['-Werror=unguarded-availability-new']
[host_machine]
system = 'darwin'
subsystem = 'macos'
kernel = 'xnu'
cpu_family = '$cpu'
cpu = '$cpu'
endian = 'little'
EOF

echo "$SRCS" | while read -r url sum; do
    [ -n "$url" ] || continue
    f=$S/${url##*/}
    curl -fsSL -o "$f" "$url"
    echo "$sum  $f" | shasum -a 256 -c - >/dev/null ||
        { echo "deps: wrong sha256: $url" >&2; exit 1; }
    tar -C "$S" -xf "$f"
done

# meson NAME OPTIONS: build and install the meson project in $S/NAME
mes() {
    d=$S/$1; shift
    meson setup "$d/b" "$d" --cross-file "$P/cross.txt" --prefix "$P" \
        --libdir lib --buildtype release -Ddefault_library=shared "$@" > "$d.log" 2>&1 &&
        ninja -C "$d/b" install >> "$d.log" 2>&1 ||
        { tail -40 "$d.log"; echo "deps: $d failed, see $d.log" >&2; exit 1; }
}
# cmake NAME OPTIONS
cmk() {
    d=$S/$1; shift
    cmake -S "$d" -B "$d/b" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$P" -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_OSX_ARCHITECTURES=$A -DCMAKE_OSX_DEPLOYMENT_TARGET=$MINOS \
        -DCMAKE_PREFIX_PATH="$P" -DCMAKE_IGNORE_PREFIX_PATH="/opt/homebrew;/usr/local" \
        "$@" > "$d.log" 2>&1 &&
        ninja -C "$d/b" install >> "$d.log" 2>&1 ||
        { tail -40 "$d.log"; echo "deps: $d failed, see $d.log" >&2; exit 1; }
}
mes glib-2.90.2 -Dtests=false -Dnls=disabled -Dintrospection=disabled \
    -Ddocumentation=false -Dman-pages=disabled -Dsysprof=disabled
mes pixman-0.46.4 -Dtests=disabled -Ddemos=disabled -Dgtk=disabled \
    -Dlibpng=disabled -Dopenmp=disabled
mes libslirp-v4.9.8
cmk SDL3-3.4.22 -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF \
    -DSDL_EXAMPLES=OFF -DSDL_X11=OFF
cmk sdl2-compat-2.32.74 -DSDL2COMPAT_TESTS=OFF
# QEMU asks pkg-config for sdl2, as Homebrew's sdl2-compat names it
[ -e "$P/lib/pkgconfig/sdl2.pc" ] || ln -s sdl2-compat.pc "$P/lib/pkgconfig/sdl2.pc"

# Every library names itself and the others by full path in PREFIX, the
# way Homebrew's do, so build-mac.sh can bundle them the same way.
for l in "$P"/lib/*.dylib; do
    [ -L "$l" ] && continue
    id=$(otool -D "$l" | sed -n 2p)
    install_name_tool -id "$P/lib/${id##*/}" "$l" 2>/dev/null
    for d in $(otool -L "$l" | awk 'NR>1 && $1 ~ /^@rpath\// {print $1}'); do
        install_name_tool -change "$d" "$P/lib/${d#@rpath/}" "$l" 2>/dev/null
    done
done
for l in "$P"/lib/*.dylib; do
    [ -L "$l" ] && continue
    case $(lipo -archs "$l") in
    "$A") ;;
    *) echo "deps: $l is not $A only" >&2; exit 1 ;;
    esac
    # a weak import is a call that may be NULL on MINOS; only SDL checks them
    case ${l##*/} in libSDL*) continue ;; esac
    if nm -m "$l" | grep -q 'undefined) weak'; then
        echo "deps: $l uses what macOS $MINOS may lack:" >&2
        nm -m "$l" | grep 'undefined) weak' >&2
        exit 1
    fi
done
rm -rf "$S"
echo "$stamp" > "$P/stamp"
echo "deps: $P is ready"
