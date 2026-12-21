#!/bin/sh
# Packs a Linux or macOS build into dist/ with the license notices.
#   scripts/package.sh <build folder> <name, such as linux-x64>
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=$root/$1
version=$(sed -n 's/.*project(ChipWrite VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")
name=ChipWrite-$version-$2
out=$root/dist/$name
rm -rf "$out"
mkdir -p "$out"
cp "$build/chipwrite" "$build/chipwrite-render" "$root/LICENSE" "$root/README.md" "$out/"

notices=$out/THIRD-PARTY-LICENSES.txt
echo "ChipWrite includes the following libraries." > "$notices"
for entry in "SDL:sdl3-src/LICENSE.txt" "Dear ImGui:imgui-src/LICENSE.txt" "libogg:ogg-src/COPYING" \
             "libvorbis:vorbis-src/COPYING" "libFLAC:flac-src/COPYING.Xiph"; do
    printf '\n\n==================== %s ====================\n\n' "${entry%%:*}" >> "$notices"
    cat "$build/_deps/${entry#*:}" >> "$notices"
done

tar -czf "$root/dist/$name.tar.gz" -C "$root/dist" "$name"
echo "$root/dist/$name.tar.gz"
# The same files without the folder, which the program's own updater takes.
rm -f "$root/dist/$name.zip"
(cd "$out" && zip -q -r "$root/dist/$name.zip" .)
echo "$root/dist/$name.zip"
