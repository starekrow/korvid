#!/usr/bin/env python3
# Makes Cellar.gltf, a level saved whole as a glTF scene (3D slice 3): what the gallery's
# `level3` scene draws and the level cook's bytes are pinned on (cooked.sha256). A room 8 m
# by 6: a floor, three walls, a crate, a pillar and a ramp onto a ledge, each with a box
# collider (`*_col` nodes, the ramp its own triangles), two torches (KHR_lights_punctual
# point lights), and a node of class "spawn" for a game. Made here, not downloaded: Apache
# 2.0, as the repository is.
#   python3 make_cellar.py
import base64, json, os, struct

BOX_FACES = [(0, 4, 6, 2), (1, 3, 7, 5), (0, 1, 5, 4), (2, 6, 7, 3), (0, 2, 3, 1), (4, 5, 7, 6)]


def box(lo, hi):
    v = [(hi[0] if i & 1 else lo[0], hi[1] if i & 2 else lo[1], hi[2] if i & 4 else lo[2]) for i in range(8)]
    idx = []
    for a, b, c, d in BOX_FACES:
        idx += [a, b, c, a, c, d]
    return v, idx


blob, views, accessors, meshes, nodes, roots = b"", [], [], [], [], []
materials = [
    {"name": "stone", "pbrMetallicRoughness": {"baseColorFactor": [0.42, 0.4, 0.38, 1], "metallicFactor": 0, "roughnessFactor": 0.9}},
    {"name": "wall", "pbrMetallicRoughness": {"baseColorFactor": [0.6, 0.55, 0.48, 1], "metallicFactor": 0, "roughnessFactor": 0.85}},
    {"name": "wood", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.32, 0.16, 1], "metallicFactor": 0, "roughnessFactor": 0.7}},
]
STONE, WALL, WOOD = 0, 1, 2


def mesh(name, verts, idx, material=None):
    global blob
    pos = b"".join(struct.pack("<3f", *v) for v in verts)
    ind = struct.pack("<%dH" % len(idx), *idx)
    views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(pos), "target": 34962})
    blob += pos
    views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(ind), "target": 34963})
    blob += ind + b"\0" * (-len(ind) % 4)
    accessors.append({"bufferView": len(views) - 2, "componentType": 5126, "count": len(verts), "type": "VEC3",
                      "min": [min(v[k] for v in verts) for k in range(3)], "max": [max(v[k] for v in verts) for k in range(3)]})
    accessors.append({"bufferView": len(views) - 1, "componentType": 5123, "count": len(idx), "type": "SCALAR"})
    prim = {"attributes": {"POSITION": len(accessors) - 2}, "indices": len(accessors) - 1}
    if material is not None:
        prim["material"] = material
    meshes.append({"name": name, "primitives": [prim]})
    return len(meshes) - 1


def solid(name, lo, hi, material, surface=None):
    """A box that is drawn, with the same box as its collider under it."""
    v, idx = box(lo, hi)
    extras = {"collider": "box", "layer": 1}
    if surface is not None:
        extras["surface"] = surface
    nodes.append({"name": name, "mesh": mesh(name, v, idx, material), "children": [len(nodes) + 1]})
    roots.append(len(nodes) - 1)
    nodes.append({"name": name + "_col", "mesh": mesh(name + "_col", v, idx), "extras": extras})


solid("floor", (-4, -0.2, -3), (4, 0, 3), STONE, surface=1)
solid("wall_north", (-4, 0, -3), (4, 2.4, -2.8), WALL)
solid("wall_west", (-4, 0, -2.8), (-3.8, 2.4, 3), WALL)
solid("wall_east", (3.8, 0, -2.8), (4, 2.4, 3), WALL)
solid("ledge", (1, 0, -2.8), (3.8, 0.8, -1), STONE, surface=1)
solid("crate", (-2.6, 0, 0.4), (-1.6, 1.0, 1.4), WOOD, surface=2)
solid("pillar", (-0.3, 0, -0.9), (0.3, 2.4, -0.3), WALL)
# The ramp onto the ledge, from the west: its own triangles are its collider.
ramp_v = [(-1, 0, -2.8), (1, 0, -2.8), (-1, 0, -1), (1, 0, -1), (1, 0.8, -2.8), (1, 0.8, -1)]
ramp_i = [0, 2, 5, 0, 5, 4, 0, 4, 1, 2, 3, 5, 1, 4, 5, 1, 5, 3, 0, 1, 3, 0, 3, 2]
nodes.append({"name": "ramp", "mesh": mesh("ramp", ramp_v, ramp_i, WOOD), "extras": {"collider": "visual", "layer": 1, "surface": 2}})
roots.append(len(nodes) - 1)
# A spawn point for a game, with properties of each kind, and two torches.
nodes.append({"name": "start", "translation": [-2.5, 0, 2], "extras": {"class": "spawn", "facing": 90, "weight": 0.5, "first": True, "tint": "#ff8040"}})
roots.append(len(nodes) - 1)
lights = [
    {"name": "torch_west", "type": "point", "color": [1.0, 0.62, 0.3], "intensity": 14.0, "range": 7.0},
    {"name": "torch_east", "type": "point", "color": [0.55, 0.7, 1.0], "intensity": 9.0, "range": 6.0},
]
nodes.append({"name": "torch_west", "translation": [-2.8, 1.8, -1.6], "extensions": {"KHR_lights_punctual": {"light": 0}}})
roots.append(len(nodes) - 1)
nodes.append({"name": "torch_east", "translation": [2.4, 2.0, 1.2], "extensions": {"KHR_lights_punctual": {"light": 1}}})
roots.append(len(nodes) - 1)

doc = {
    "asset": {"version": "2.0", "generator": "korvid make_cellar.py"},
    "extensionsUsed": ["KHR_lights_punctual"],
    "extensions": {"KHR_lights_punctual": {"lights": lights}},
    "scene": 0,
    "scenes": [{"name": "cellar", "nodes": roots, "extras": {"name": "The cellar"}}],
    "nodes": nodes, "meshes": meshes, "materials": materials, "accessors": accessors, "bufferViews": views,
    "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}],
}
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "Cellar.gltf"), "w", newline="\n") as f:
    f.write(json.dumps(doc, separators=(",", ":")) + "\n")
