#!/usr/bin/env bash
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: linux_libs.sh <prefix>"; echo "Builds SDL3 and fmt, which Ubuntu 24.04 lacks or has too old, into <prefix>."; exit 1; }
mkdir -p "$1"
prefix=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

get() {
	curl -fsSL --retry 3 -o "$work/$3" "$1"
	echo "$2  $work/$3" | sha256sum -c --quiet -
}
make_it() {
	cmake -S "$1" -B "$1/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib "${@:2}"
	cmake --build "$1/build"
	cmake --install "$1/build"
}

get https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz \
	f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f sdl.tar.gz
tar -xzf "$work/sdl.tar.gz" -C "$work"
make_it "$work/SDL3-3.4.20" -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF -DSDL_SHARED=ON
install -Dm644 "$work/SDL3-3.4.20/LICENSE.txt" "$prefix/share/licenses/SDL3/LICENSE.txt"

get https://github.com/fmtlib/fmt/releases/download/12.2.1/fmt-12.2.1.zip \
	870a49acec5bcdab236aeea834ebd7f0b8548a7d8cea33c996b6873a37f2d50c fmt.zip
unzip -q "$work/fmt.zip" -d "$work"
make_it "$work/fmt-12.2.1" -DFMT_TEST=OFF -DFMT_DOC=OFF -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
install -Dm644 "$work/fmt-12.2.1/LICENSE" "$prefix/share/licenses/fmt/LICENSE"
