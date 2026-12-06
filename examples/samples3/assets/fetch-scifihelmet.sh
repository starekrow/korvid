#!/bin/sh
# SciFiHelmet (Khronos glTF-Sample-Assets, CC0-1.0; Michael Pavlovic, Norbert Nopper): the
# whole model among the samples, 29 MB of textures, so it is fetched rather than kept in the
# repository. Pinned to a commit, each file checked by its SHA-256. Run from anywhere:
#   examples/samples3/assets/fetch-scifihelmet.sh
set -eu
# The directory as curl reads a path: native on Windows (C:/...; Git Bash's /c/... is not
# turned into one for it when the path holds a quote, and curl then cannot open its output).
here=$(cd "$(dirname "$0")" && { pwd -W 2>/dev/null || pwd; })
dir="$here/SciFiHelmet"
sha=e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea
base="https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/$sha/Models/SciFiHelmet"
mkdir -p "$dir"
while read -r want file path; do
    out="$dir/$file"
    if [ -f "$out" ] && echo "$want  $out" | sha256sum -c - >/dev/null 2>&1; then continue; fi
    curl -sSfL -o "$out.part" "$base/$path"
    echo "$want  $out.part" | sha256sum -c - >/dev/null 2>&1 || { echo "fetch-scifihelmet: $file is not what was pinned" >&2; rm -f "$out.part"; exit 1; }
    mv "$out.part" "$out"
done <<'LIST'
a0b16736890a481ffdbfb1c9a10c7e24130edc6a370dd1d8d7baf4e5078e5e28 LICENSE.md LICENSE.md
77afbbaee743a7bdfb17b067a29155e3522bfc4c209f0e8c67427edc4063fe88 metadata.json metadata.json
4b9e64c5337ddaba5b44821d76786bcad3b5b78f877cf034ec6163dc8baca35a SciFiHelmet.gltf glTF/SciFiHelmet.gltf
6a7af42896359f8e0d9ba65260cbb7b1a1d36aa787439d3775a48aba1f9a25ba SciFiHelmet.bin glTF/SciFiHelmet.bin
bda08dd029775ea0964d5721b779a639da091222eaa750233ba34e01e3eeace2 SciFiHelmet_BaseColor.png glTF/SciFiHelmet_BaseColor.png
f38f025af3201697679e2a04ba4cf01b4506e68ce4e0e0f09c268a7dfb80b2c3 SciFiHelmet_MetallicRoughness.png glTF/SciFiHelmet_MetallicRoughness.png
437c034b60900b503bb41be3328011ab3b7602c8454f8eebcab98929ea25fe99 SciFiHelmet_Normal.png glTF/SciFiHelmet_Normal.png
95823e77b0a6e45308b53be4fdf1b7a7b6ac085c190dc1c5ef47097d0e35eb2f SciFiHelmet_AmbientOcclusion.png glTF/SciFiHelmet_AmbientOcclusion.png
LIST
echo "fetch-scifihelmet: $dir"
