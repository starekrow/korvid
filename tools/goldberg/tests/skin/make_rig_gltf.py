#!/usr/bin/env python3
# Makes rig.gltf, the skinned model the glTF cook's skins and clips are tested on (3D slice
# 4): a square tube two meters tall, three rings of four corners, on a chain of five joints
# (base, mid and tip up the tube; x1 and x2 at the tip), and three animations. Written twice,
# beside itself: as rig.gltf (to look at) and as rig_gltf.inc, the same text as a C++ string
# for tests/main.cc, which holds what the cook must make of it. Run this again only to change
# the model, and change the test with it.
#
# What it tests:
# - the bottom ring is all `base`; the middle ring is mid 0.5, base and tip 0.25 each (a tie,
#   broken to the lower joint; 255 made up on the heaviest); the top ring has five weights
#   in two sets (JOINTS_1, WEIGHTS_1), of which the cook keeps the heaviest four;
# - `bend` turns `mid` linearly through three keys, the last given in the other hemisphere;
# - `rise` steps `base` up, and has a cubic-spline track the cook leaves out;
# - joints as unsigned bytes, weights as floats, inverse binds as glTF's matrices.
#
#   python3 make_rig_gltf.py
import base64, json, math, os, struct

blob = b""
views, accessors = [], []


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
# The tube: rings at y = 0, 1, 2; corners at (+-0.25, +-0.25).
corners = [(-0.25, -0.25), (0.25, -0.25), (0.25, 0.25), (-0.25, 0.25)]
pos = [(x, y, z) for y in (0.0, 1.0, 2.0) for (x, z) in corners]
idx = []
for ring in (0, 1):
    for k in range(4):
        a, b = ring * 4 + k, ring * 4 + (k + 1) % 4
        c, d = a + 4, b + 4
        idx += [a, b, d, a, d, c]
J = {"base": 0, "mid": 1, "tip": 2, "x1": 3, "x2": 4}
joints0, weights0, joints1, weights1 = [], [], [], []
for v in range(12):
    ring = v // 4
    if ring == 0:
        joints0.append((0, 0, 0, 0)); weights0.append((1, 0, 0, 0))
        joints1.append((0, 0, 0, 0)); weights1.append((0, 0, 0, 0))
    elif ring == 1:
        joints0.append((J["base"], J["mid"], J["tip"], 0)); weights0.append((0.25, 0.5, 0.25, 0))
        joints1.append((0, 0, 0, 0)); weights1.append((0, 0, 0, 0))
    else:
        joints0.append((J["tip"], J["mid"], J["base"], J["x1"])); weights0.append((0.5, 0.2, 0.15, 0.1))
        joints1.append((J["x2"], 0, 0, 0)); weights1.append((0.05, 0, 0, 0))

a_pos = add(b"".join(struct.pack("<3f", *p) for p in pos), FLOAT, "VEC3", 12, 34962,
            ([-0.25, 0.0, -0.25], [0.25, 2.0, 0.25]))
a_idx = add(struct.pack("<%dH" % len(idx), *idx), USHORT, "SCALAR", len(idx), 34963)
a_j0 = add(b"".join(struct.pack("<4B", *j) for j in joints0), UBYTE, "VEC4", 12, 34962)
a_w0 = add(b"".join(struct.pack("<4f", *w) for w in weights0), FLOAT, "VEC4", 12, 34962)
a_j1 = add(b"".join(struct.pack("<4B", *j) for j in joints1), UBYTE, "VEC4", 12, 34962)
a_w1 = add(b"".join(struct.pack("<4f", *w) for w in weights1), FLOAT, "VEC4", 12, 34962)

# The joints' places in the model: base at 0, mid at 1, tip (and x1, x2) at 2. An inverse
# bind is the inverse of that: a translation down, column-major as glTF has it.
heights = [0.0, 1.0, 2.0, 2.0, 2.0]
ibm = b"".join(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -h, 0, 1) for h in heights)
a_ibm = add(ibm, FLOAT, "MAT4", 5)

s = math.sin(math.pi / 8)
co = math.cos(math.pi / 8)
r2 = math.sqrt(0.5)
a_bend_t = add(struct.pack("<3f", 0, 0.5, 1), FLOAT, "SCALAR", 3, minmax=([0.0], [1.0]))
a_bend_v = add(struct.pack("<12f", 0, 0, 0, 1, 0, 0, s, co, 0, 0, -r2, -r2), FLOAT, "VEC4", 3)
a_rise_t = add(struct.pack("<2f", 0, 0.25), FLOAT, "SCALAR", 2, minmax=([0.0], [0.25]))
a_rise_v = add(struct.pack("<6f", 0, 0, 0, 0, 0.5, 0), FLOAT, "VEC3", 2)
# A cubic spline: in-tangent, value, out-tangent a key.
a_cubic_t = add(struct.pack("<2f", 0, 0.25), FLOAT, "SCALAR", 2, minmax=([0.0], [0.25]))
a_cubic_v = add(struct.pack("<18f", *([0] * 18)), FLOAT, "VEC3", 6)

nodes = [
    {"name": "body", "mesh": 0, "skin": 0},
    {"name": "base", "children": [2]},
    {"name": "mid", "translation": [0, 1, 0], "children": [3]},
    {"name": "tip", "translation": [0, 1, 0], "children": [4, 5]},
    {"name": "x1"},
    {"name": "x2"},
]
doc = {
    "asset": {"version": "2.0", "generator": "korvid make_rig_gltf.py"},
    "scene": 0,
    "scenes": [{"nodes": [0, 1]}],
    "nodes": nodes,
    "meshes": [{"name": "tube", "primitives": [{"attributes": {"POSITION": a_pos, "JOINTS_0": a_j0, "WEIGHTS_0": a_w0, "JOINTS_1": a_j1, "WEIGHTS_1": a_w1}, "indices": a_idx}]}],
    "skins": [{"name": "rig", "joints": [1, 2, 3, 4, 5], "inverseBindMatrices": a_ibm, "skeleton": 1}],
    "animations": [
        {"name": "bend", "samplers": [{"input": a_bend_t, "output": a_bend_v, "interpolation": "LINEAR"}],
         "channels": [{"sampler": 0, "target": {"node": 2, "path": "rotation"}}]},
        {"name": "rise", "samplers": [{"input": a_rise_t, "output": a_rise_v, "interpolation": "STEP"},
                                      {"input": a_cubic_t, "output": a_cubic_v, "interpolation": "CUBICSPLINE"}],
         "channels": [{"sampler": 0, "target": {"node": 1, "path": "translation"}},
                      {"sampler": 1, "target": {"node": 3, "path": "scale"}}]},
    ],
    "accessors": accessors,
    "bufferViews": views,
    "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}],
}
text = json.dumps(doc, separators=(",", ":"))
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "rig.gltf"), "w", newline="\n") as f:
    f.write(text + "\n")
with open(os.path.join(here, "rig_gltf.inc"), "w", newline="\n") as f:
    f.write("// Made by make_rig_gltf.py: rig.gltf as a string.\nR\"gltf(" + text + ")gltf\"\n")
