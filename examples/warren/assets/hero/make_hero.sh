#!/usr/bin/env bash
# warren's hero (3D slice 4): Mixamo's character "Ch39" and four of its clips, made one
# .blend by tools/mixamo-import.py (textures to 1024 pixels, root motion out, the material
# made plain), then exported as goldberg exports a .blend, so no build needs Blender. Only the
# .glb is kept: the .blend is made in a temporary folder and thrown away. The clip
# FBXs are here; the character's is not (42 MB, four 4096-pixel textures): download it from
# Mixamo (LICENSE-Mixamo.txt) and give its path. BLENDER names the program, or blender on PATH.
#   examples/warren/assets/hero/make_hero.sh ~/Downloads/Ch39_nonPBR.fbx
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 <Ch39_nonPBR.fbx>" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
tools=$(cd "$here/../../../../tools" && pwd)
blender=${BLENDER:-blender}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$blender" -b --factory-startup --python-exit-code 1 --python "$tools/mixamo-import.py" -- \
    --out "$work/hero.blend" --texture-size 1024 "$1" \
    idle="$here/idle.fbx" walk="$here/walk.fbx" run="$here/run.fbx" swing="$here/swing.fbx"
BLENDER="$blender" "$tools/blend-export.sh" "$work/hero.blend" "$here/hero.glb"
