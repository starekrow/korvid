#!/usr/bin/env python3
# Makes colliders.gltf, the model the collider cook is tested on (3D slice 3): a floor, a
# crate, a pillar, a ball, a wall and a ramp, each with a collider said one of the ways the
# convention allows, and a hull around all of it that belongs to no node. Positions and
# indices only, in one buffer inside the file. Writes it twice, beside itself: as
# colliders.gltf (to look at: `viewer3 colliders.gltf`) and as colliders_gltf.inc, the same
# text as a C++ string for tests/main.cc, which holds what the cook must make of it. Run
# this again only to change the model, and change the test with it.
#
#   python3 make_colliders.py
import base64, json, os, struct

def box(hx, hy, hz):
    v = [(x, y, z) for z in (-hz, hz) for y in (-hy, hy) for x in (-hx, hx)]
    i = [0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5]
    return v, i

meshes = [
    ("plane", [(-4, 0, -4), (4, 0, -4), (4, 0, 4), (-4, 0, 4)], [0, 2, 1, 0, 3, 2]),
    ("cube",) + box(0.5, 0.5, 0.5),
    ("post",) + box(0.3, 1.5, 0.3),
    ("gem", [(0.5, 0, 0), (-0.5, 0, 0), (0, 0.5, 0), (0, -0.5, 0), (0, 0, 0.5), (0, 0, -0.5)],
     [0, 2, 4, 2, 1, 4, 1, 3, 4, 3, 0, 4, 2, 0, 5, 1, 2, 5, 3, 1, 5, 0, 3, 5]),
    ("slab",) + box(2, 1, 0.1),
    ("wedge", [(0, 0, -1), (3, 0, -1), (3, 1.5, -1), (0, 0, 1), (3, 0, 1), (3, 1.5, 1)],
     [0, 2, 1, 3, 4, 5, 0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4, 0, 3, 5, 0, 5, 2]),
    ("big",) + box(0.5, 0.5, 0.5),
    ("gem_col", [(0.5, 0, 0), (-0.5, 0, 0), (0, 0.5, 0), (0, -0.5, 0), (0, 0, 0.5), (0, 0, -0.5)],
     [0, 2, 4, 2, 1, 4, 1, 3, 4, 3, 0, 4, 2, 0, 5, 1, 2, 5, 3, 1, 5, 0, 3, 5]),
]

blob, views, accessors, out_meshes = b"", [], [], []
for name, verts, idx in meshes:
    pos = b"".join(struct.pack("<3f", *v) for v in verts)
    ind = struct.pack("<%dH" % len(idx), *idx)
    views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(pos), "target": 34962})
    blob += pos
    views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(ind), "target": 34963})
    blob += ind + b"\0" * (-len(ind) % 4)
    accessors.append({"bufferView": len(views) - 2, "componentType": 5126, "count": len(verts), "type": "VEC3",
                      "min": [min(v[k] for v in verts) for k in range(3)], "max": [max(v[k] for v in verts) for k in range(3)]})
    accessors.append({"bufferView": len(views) - 1, "componentType": 5123, "count": len(idx), "type": "SCALAR"})
    out_meshes.append({"name": name, "primitives": [{"attributes": {"POSITION": len(accessors) - 2}, "indices": len(accessors) - 1}]})

h = 2 ** -0.5
nodes = [
    {"name": "floor", "mesh": 0, "extras": {"collider": "visual", "layer": "ground", "surface": "stone"}},
    {"name": "crate", "mesh": 1, "translation": [0, 0.5, 0], "children": [2]},
    {"name": "crate_col", "mesh": 1},
    {"name": "pillar", "mesh": 2, "translation": [2, 1.5, 0], "children": [4]},
    {"name": "pillar_shape", "mesh": 2, "extras": {"collider": "capsule", "layer": "wall"}},
    {"name": "ball", "mesh": 3, "translation": [-2, 0.5, 0], "children": [6]},
    {"name": "ball_col.001", "mesh": 7, "scale": [2, 2, 2], "extras": {"collider": "sphere", "layer": "prop", "surface": "wood"}},
    {"name": "wall", "mesh": 4, "translation": [0, 1, -3], "rotation": [0, h, 0, h], "children": [8]},
    {"name": "wall_col", "mesh": 4, "translation": [0, 0, 0.5], "extras": {"collider": "box", "layer": "wall ground", "surface": 3}},
    {"name": "ramp", "mesh": 5, "children": [10]},
    {"name": "ramp_col", "mesh": 5, "extras": {"collider": "mesh", "layer": 2}},
    {"name": "bounds_col", "mesh": 6, "scale": [5, 3, 5]},
]
doc = {
    "asset": {"version": "2.0", "generator": "korvid make_colliders.py"},
    "scene": 0,
    "scenes": [{"nodes": [0, 1, 3, 5, 7, 9, 11]}],
    "nodes": nodes,
    "meshes": out_meshes,
    "accessors": accessors,
    "bufferViews": views,
    "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}],
}
text = json.dumps(doc, separators=(",", ":"))
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "colliders.gltf"), "w", newline="\n") as f:
    f.write(text + "\n")
with open(os.path.join(here, "colliders_gltf.inc"), "w", newline="\n") as f:
    f.write("// Made by make_colliders.py: colliders.gltf as a string.\n")
    # In pieces: MSVC stops a string literal at 16 KB.
    for at in range(0, len(text), 2000):
        f.write('R"gltf(' + text[at:at + 2000] + ')gltf"\n')
