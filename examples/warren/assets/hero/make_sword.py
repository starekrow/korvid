#!/usr/bin/env python3
# Makes sword.gltf, the hero's sword (3D slice 4): boxes, made here, not downloaded (Apache
# 2.0, as the repository is). The grip's middle is the origin and the blade runs along +z,
# its edges up and down (+y, -y), its flat facing x: warren hangs it from the hero's right
# hand by a socket, the grip across the palm.
#   python3 make_sword.py
import base64, json, os, struct

# (center, half size, material): grip leather, the rest steel.
BOXES = [
    ((0.0, 0.0, 0.0), (0.016, 0.016, 0.075), 1),     # grip
    ((0.0, 0.0, -0.095), (0.024, 0.024, 0.022), 0),  # pommel
    ((0.0, 0.0, 0.088), (0.022, 0.11, 0.016), 0),    # guard
    ((0.0, 0.0, 0.49), (0.006, 0.028, 0.39), 0),     # blade
]

FACES = [  # normal, then two axes across the face (their cross is the normal)
    ((1, 0, 0), (0, 1, 0), (0, 0, 1)), ((-1, 0, 0), (0, 0, 1), (0, 1, 0)),
    ((0, 1, 0), (0, 0, 1), (1, 0, 0)), ((0, -1, 0), (1, 0, 0), (0, 0, 1)),
    ((0, 0, 1), (1, 0, 0), (0, 1, 0)), ((0, 0, -1), (0, 1, 0), (1, 0, 0)),
]

blob, views, accessors = b"", [], []


def add(data, comp, typ, count, target=None, minmax=None):
    global blob
    while len(blob) % 4:
        blob += b"\0"
    view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
    if target:
        view["target"] = target
    views.append(view)
    blob += data
    acc = {"bufferView": len(views) - 1, "componentType": comp, "count": count, "type": typ}
    if minmax:
        acc["min"], acc["max"] = minmax
    accessors.append(acc)
    return len(accessors) - 1


primitives = []
for mat in (0, 1):
    pos, nrm, idx = [], [], []
    for c, h, m in BOXES:
        if m != mat:
            continue
        for n, u, v in FACES:
            base = len(pos)
            for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                pos.append(tuple(c[k] + h[k] * (n[k] + su * u[k] + sv * v[k]) for k in range(3)))
                nrm.append(n)
            idx += [base, base + 1, base + 2, base, base + 2, base + 3]
    lo = [min(p[k] for p in pos) for k in range(3)]
    hi = [max(p[k] for p in pos) for k in range(3)]
    a_pos = add(b"".join(struct.pack("<3f", *p) for p in pos), 5126, "VEC3", len(pos), 34962, (lo, hi))
    a_nrm = add(b"".join(struct.pack("<3f", *n) for n in nrm), 5126, "VEC3", len(nrm), 34962)
    a_idx = add(struct.pack("<%dH" % len(idx), *idx), 5123, "SCALAR", len(idx), 34963)
    primitives.append({"attributes": {"POSITION": a_pos, "NORMAL": a_nrm}, "indices": a_idx, "material": mat})

doc = {
    "asset": {"version": "2.0", "generator": "korvid make_sword.py"},
    "scene": 0,
    "scenes": [{"name": "sword", "nodes": [0]}],
    "nodes": [{"name": "sword", "mesh": 0}],
    "materials": [
        {"name": "steel", "pbrMetallicRoughness": {"baseColorFactor": [0.78, 0.8, 0.83, 1], "metallicFactor": 0.9, "roughnessFactor": 0.32}},
        {"name": "leather", "pbrMetallicRoughness": {"baseColorFactor": [0.25, 0.14, 0.07, 1], "metallicFactor": 0, "roughnessFactor": 0.8}},
    ],
    "meshes": [{"name": "sword", "primitives": primitives}],
    "accessors": accessors,
    "bufferViews": views,
    "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}],
}
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "sword.gltf"), "w", newline="\n") as f:
    f.write(json.dumps(doc, separators=(",", ":")) + "\n")
