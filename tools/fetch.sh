#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
tp="$root/third_party"
mkdir -p "$tp"

cemu="$tp/cemu"
cemu_commit=a53cf0ece75964aa361056edab46f281dcc0bc44
if [ -d "$cemu/src" ]; then
	echo "third_party/cemu is there already. Delete it to fetch it again."
else
	git init -q "$cemu"
	git -C "$cemu" fetch -q --depth 1 https://github.com/cemu-project/Cemu.git "$cemu_commit"
	git -C "$cemu" -c advice.detachedHead=false checkout -q --force "$cemu_commit"
	for patch in cemu-mingw cemu-sheikah; do
		git -C "$cemu" apply --whitespace=nowarn "$root/patches/$patch.patch"
	done
fi

if [ ! -f "$tp/imgui/imgui.cpp" ]; then
	git -c advice.detachedHead=false clone -q --depth 1 --branch v1.91.5 https://github.com/ocornut/imgui.git "$tp/imgui"
fi
echo "third_party ready"
