#!/usr/bin/env bash
# A .blend exported to a .glb as goldberg's blend converter exports it (the same script, the
# same settings), for content a build cooks without Blender: the .glb is committed beside its
# .blend (orbit's brazier). BLENDER names the program, or blender on PATH.
#   tools/blend-export.sh examples/orbit/assets/brazier.blend examples/orbit/assets/brazier.glb
set -euo pipefail
[ $# -eq 2 ] || { echo "usage: $0 <in.blend> <out.glb>" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
blender=${BLENDER:-blender}
out=$(realpath -m "$2")
"$blender" -b --factory-startup "$1" --python "$here/goldberg/converters/blend_export.py" -- "$out" >/dev/null
[ -f "$out" ] || { echo "$0: Blender wrote no $out" >&2; exit 1; }
echo "$out"
