#!/usr/bin/env python3
# Makes Rig.gltf, a skinned model made by script (3D slice 4): what the gallery's `skin3`
# scene draws and the cook's skinned bytes are pinned on (../cooked.sha256). An octagonal
# column two meters tall, nine rings, on three joints up its middle (base at 0, mid at 0.75,
# tip at 1.5), each ring weighted smoothly between the joints beside it; a lit orange
# material; and two clips: "bend" (mid and tip each turn a quarter about +z over a second,
# linearly) and "twist" (tip turns half a turn about +y, stepped at half a second). Made
# here, not downloaded: Apache 2.0, as the repository is.
#   python3 make_rig.py
import base64, json, math, os, struct

RINGS, SIDES, HEIGHT, RADIUS = 9, 8, 2.0, 0.18
JOINT_Y = [0.0, 0.75, 1.5]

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


FLOAT, UBYTE, USHORT = 5126, 5121, 5123


def weights_at(y):
    """Joint weights at a height: linear between the two joints around it, the top all tip."""
    if y >= JOINT_Y[2]:
        return [(2, 1.0)]
    for j in range(2):
        a, b = JOINT_Y[j], JOINT_Y[j + 1]
        if a <= y <= b:
            t = (y - a) / (b - a)
            return [(j, 1.0 - t), (j + 1, t)]
    return [(0, 1.0)]


pos, nrm, joints, weights = [], [], [], []
for r in range(RINGS):
    y = HEIGHT * r / (RINGS - 1)
    ws = weights_at(y)
    for k in range(SIDES):
        a = 2.0 * math.pi * k / SIDES
        pos.append((RADIUS * math.cos(a), y, RADIUS * math.sin(a)))
        nrm.append((math.cos(a), 0.0, math.sin(a)))
        js = [w[0] for w in ws] + [0] * (4 - len(ws))
        wv = [w[1] for w in ws] + [0.0] * (4 - len(ws))
        joints.append(js)
        weights.append(wv)
idx = []
for r in range(RINGS - 1):
    for k in range(SIDES):
        a, b = r * SIDES + k, r * SIDES + (k + 1) % SIDES
        idx += [a, b + SIDES, b, a, a + SIDES, b + SIDES]

a_pos = add(b"".join(struct.pack("<3f", *p) for p in pos), FLOAT, "VEC3", len(pos), 34962,
            ([-RADIUS, 0.0, -RADIUS], [RADIUS, HEIGHT, RADIUS]))
a_nrm = add(b"".join(struct.pack("<3f", *n) for n in nrm), FLOAT, "VEC3", len(nrm), 34962)
a_j = add(b"".join(struct.pack("<4B", *j) for j in joints), UBYTE, "VEC4", len(joints), 34962)
a_w = add(b"".join(struct.pack("<4f", *w) for w in weights), FLOAT, "VEC4", len(weights), 34962)
a_idx = add(struct.pack("<%dH" % len(idx), *idx), USHORT, "SCALAR", len(idx), 34963)
a_ibm = add(b"".join(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -y, 0, 1) for y in JOINT_Y), FLOAT, "MAT4", 3)


def quat(axis, angle):
    s = math.sin(angle / 2.0)
    return [axis[0] * s, axis[1] * s, axis[2] * s, math.cos(angle / 2.0)]


a_bend_t = add(struct.pack("<2f", 0.0, 1.0), FLOAT, "SCALAR", 2, minmax=([0.0], [1.0]))
a_bend_v = add(struct.pack("<8f", *(quat((0, 0, 1), 0.0) + quat((0, 0, 1), math.pi / 2))), FLOAT, "VEC4", 2)
a_twist_t = add(struct.pack("<2f", 0.0, 0.5), FLOAT, "SCALAR", 2, minmax=([0.0], [0.5]))
a_twist_v = add(struct.pack("<8f", *(quat((0, 1, 0), 0.0) + quat((0, 1, 0), math.pi))), FLOAT, "VEC4", 2)

nodes = [
    {"name": "column", "mesh": 0, "skin": 0},
    {"name": "base", "children": [2]},
    {"name": "mid", "translation": [0, JOINT_Y[1], 0], "children": [3]},
    {"name": "tip", "translation": [0, JOINT_Y[2] - JOINT_Y[1], 0]},
]
doc = {
    "asset": {"version": "2.0", "generator": "korvid make_rig.py"},
    "scene": 0,
    "scenes": [{"name": "rig", "nodes": [0, 1]}],
    "nodes": nodes,
    "materials": [{"name": "orange", "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.45, 0.15, 1], "metallicFactor": 0, "roughnessFactor": 0.55}}],
    "meshes": [{"name": "column", "primitives": [{"attributes": {"POSITION": a_pos, "NORMAL": a_nrm, "JOINTS_0": a_j, "WEIGHTS_0": a_w}, "indices": a_idx, "material": 0}]}],
    "skins": [{"name": "rig", "joints": [1, 2, 3], "inverseBindMatrices": a_ibm, "skeleton": 1}],
    "animations": [
        {"name": "bend", "samplers": [{"input": a_bend_t, "output": a_bend_v, "interpolation": "LINEAR"}],
         "channels": [{"sampler": 0, "target": {"node": 2, "path": "rotation"}}, {"sampler": 0, "target": {"node": 3, "path": "rotation"}}]},
        {"name": "twist", "samplers": [{"input": a_twist_t, "output": a_twist_v, "interpolation": "STEP"}],
         "channels": [{"sampler": 0, "target": {"node": 3, "path": "rotation"}}]},
    ],
    "accessors": accessors,
    "bufferViews": views,
    "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}],
}
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "Rig.gltf"), "w", newline="\n") as f:
    f.write(json.dumps(doc, separators=(",", ":")) + "\n")
