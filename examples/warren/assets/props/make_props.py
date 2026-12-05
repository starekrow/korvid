# Makes props.blend beside this file: warren's glass and foliage (3D slice 5), one object a
# prop, each a top-level node of the exported glTF that the game places by name.
#   blender -b --factory-startup --python make_props.py
# then, from the repository's root, the .glb the build cooks:
#   BLENDER=... tools/blend-export.sh examples/warren/assets/props/props.blend examples/warren/assets/props/props.glb
#
#   lantern  glass panes in an iron frame, hung on a rod: round each of the deep's torches, its
#            middle where the light is
#   case     a glass case on a wooden base: on the crypt's altar, its origin the base's bottom
#   candle   a wax candle, standing in the case (the same origin)
#   flame    the candle's flame, blended: the documented failure (a small blended thing in a
#            large one), drawn right with a sort bias (SortBias3) in the game
#   fern     fronds as cutout cards, double-sided, its origin at its root
#   roots    hanging roots as cutout cards, its origin at the top, hanging down -y
#
# The glass and the flame are blended (glTF's BLEND), the fronds and roots cut out (MASK at
# 0.5); their textures are painted here, by script, and packed into the .blend.
#
# Written in glTF's axes (y up) and turned into Blender's (z up) as each mesh is made: (x, y,
# z) is Blender's (x, -z, y).
import math
import os

import bpy

here = os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.name = "props"


def material(name, rgb, roughness, alpha=1.0, emission=None, metallic=0.0, two_sided=False):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    bsdf = m.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = (rgb[0], rgb[1], rgb[2], 1.0)
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    if alpha < 1.0:
        bsdf.inputs["Alpha"].default_value = alpha
        m.surface_render_method = "BLENDED"
    if emission:
        bsdf.inputs["Emission Color"].default_value = (emission[0], emission[1], emission[2], 1.0)
        bsdf.inputs["Emission Strength"].default_value = emission[3]
    m.use_backface_culling = not two_sided
    return m


def painted(name, size, paint):
    """An image painted by `paint(u, v) -> (r, g, b, a)` (u right, v up, both in [0, 1]), packed."""
    img = bpy.data.images.new(name, size, size, alpha=True)
    px = []
    for y in range(size):
        for x in range(size):
            px.extend(paint((x + 0.5) / size, (y + 0.5) / size))
    img.pixels = px
    img.file_format = "PNG"
    img.pack()
    return img


def cutout(name, img, roughness):
    """A material of `img`, cut out at half its alpha, double-sided."""
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    bsdf = nt.nodes.get("Principled BSDF")
    bsdf.inputs["Roughness"].default_value = roughness
    tex = nt.nodes.new("ShaderNodeTexImage")
    tex.image = img
    tex.interpolation = "Linear"
    nt.links.new(tex.outputs["Color"], bsdf.inputs["Base Color"])
    clip = nt.nodes.new("ShaderNodeMath")
    clip.operation = "GREATER_THAN"
    clip.inputs[1].default_value = 0.5
    nt.links.new(tex.outputs["Alpha"], clip.inputs[0])
    nt.links.new(clip.outputs[0], bsdf.inputs["Alpha"])
    m.surface_render_method = "DITHERED"
    m.use_backface_culling = False
    return m


def hash01(*k):
    """A number in [0, 1) from integers: the same every run, so the textures are."""
    h = 2166136261
    for v in k:
        h = ((h ^ (v & 0xFFFFFFFF)) * 16777619) & 0xFFFFFFFF
    h ^= h >> 13
    h = (h * 0x5BD1E995) & 0xFFFFFFFF
    h ^= h >> 15
    return h / 4294967296.0


def fern_paint(u, v):
    """A frond along v: a stem, and leaflets either side that shorten toward the tip."""
    x = abs(u - 0.5)
    reach = 0.46 * math.sin(math.pi * min(1.0, v * 1.05)) ** 0.8  # the leaflets' length here
    lobe = 0.5 + 0.5 * math.cos(v * 2.0 * math.pi * 11.0 + x * 9.0)  # leaflets, slanting toward the tip
    leaf = x < reach * (0.35 + 0.65 * lobe) and v < 0.97
    stem = x < 0.018 and v < 0.98
    if not (leaf or stem):
        return (0.05, 0.12, 0.03, 0.0)
    shade = 0.75 + 0.25 * (1.0 - x / 0.5)
    if stem:
        return (0.12 * shade, 0.2 * shade, 0.05, 1.0)
    return (0.09 * shade, 0.32 * shade, 0.06 * shade, 1.0)


ROOT_STRANDS = [(0.12 + 0.76 * hash01(i, 1), 0.55 + 0.45 * hash01(i, 2), 0.006 + 0.012 * hash01(i, 3), hash01(i, 4) * 6.283) for i in range(9)]


def roots_paint(u, v):
    """Strands hanging from the top (v = 1), wavering and thinning as they go down."""
    d = 1.0 - v  # down from the top
    for cx, length, width, phase in ROOT_STRANDS:
        if d > length:
            continue
        x = cx + 0.035 * math.sin(d * 13.0 + phase) + 0.02 * math.sin(d * 31.0 + phase * 2.0)
        w = width * (1.0 - 0.7 * d / length) + 0.002
        if abs(u - x) < w:
            s = 0.8 + 0.2 * math.sin(d * 50.0 + phase)
            return (0.22 * s, 0.14 * s, 0.08 * s, 1.0)
    return (0.2, 0.13, 0.07, 0.0)


GLASS = material("props.glass", (0.75, 0.88, 0.85), 0.06, alpha=0.2, two_sided=True)
IRON = material("props.iron", (0.07, 0.07, 0.08), 0.5, metallic=0.6)
WOOD = material("props.wood", (0.3, 0.18, 0.09), 0.8)
WAX = material("props.wax", (0.88, 0.84, 0.72), 0.45)
FLAME = material("props.flame", (1.0, 0.78, 0.35), 0.9, alpha=0.75, emission=(1.0, 0.62, 0.2, 6.0), two_sided=True)
FERN = cutout("props.fern", painted("fern", 128, fern_paint), 0.75)
ROOTS = cutout("props.roots", painted("roots", 128, roots_paint), 0.9)


class Builder:
    """A mesh being made: vertices, faces, each face's material slot, each corner's uv."""

    def __init__(self):
        self.verts, self.faces, self.mats, self.uvs = [], [], [], []

    def face(self, corners, mat, uvs=None):
        base = len(self.verts)
        self.verts += corners
        self.faces.append(tuple(range(base, base + len(corners))))
        self.mats.append(mat)
        self.uvs.append(uvs or [(0.0, 0.0)] * len(corners))

    def box(self, lo, hi, mat):
        c = [(hi[0] if i & 1 else lo[0], hi[1] if i & 2 else lo[1], hi[2] if i & 4 else lo[2]) for i in range(8)]
        for f in ((0, 4, 6, 2), (1, 3, 7, 5), (0, 1, 5, 4), (2, 6, 7, 3), (0, 2, 3, 1), (4, 5, 7, 6)):
            self.face([c[i] for i in f], mat)

    def frame(self, half, y0, y1, bar, mat):
        """A square frame of four bars, `half` from its middle to the bars' outer edges."""
        h, i = half, half - bar
        self.box((-h, y0, -h), (h, y1, -i), mat)
        self.box((-h, y0, i), (h, y1, h), mat)
        self.box((-h, y0, -i), (-i, y1, i), mat)
        self.box((i, y0, -i), (h, y1, i), mat)

    def cylinder(self, r, y0, y1, sides, mat):
        ring = [(r * math.cos(2 * math.pi * k / sides), r * math.sin(2 * math.pi * k / sides)) for k in range(sides)]
        for k in range(sides):
            (x0, z0), (x1, z1) = ring[k], ring[(k + 1) % sides]
            self.face([(x0, y0, z0), (x0, y1, z0), (x1, y1, z1), (x1, y0, z1)], mat)
        self.face([(x, y1, z) for (x, z) in ring], mat)

    def card(self, base, up, side, mat):
        """A quad from `base`: `up` its length (v from 0 to 1), `side` its half width across."""
        b0 = tuple(base[k] - side[k] for k in range(3))
        b1 = tuple(base[k] + side[k] for k in range(3))
        t1 = tuple(b1[k] + up[k] for k in range(3))
        t0 = tuple(b0[k] + up[k] for k in range(3))
        self.face([b0, b1, t1, t0], mat, [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)])

    def make(self, name, mats):
        mesh = bpy.data.meshes.new(name)
        mesh.from_pydata([(x, -z, y) for (x, y, z) in self.verts], [], self.faces)
        for m in mats:
            mesh.materials.append(m)
        for poly, slot in zip(mesh.polygons, self.mats):
            poly.material_index = slot
        uv = mesh.uv_layers.new(name="uv")
        for poly, corners in zip(mesh.polygons, self.uvs):
            for li, c in zip(poly.loop_indices, corners):
                uv.data[li].uv = c
        mesh.update()
        ob = bpy.data.objects.new(name, mesh)
        scene.collection.objects.link(ob)
        return ob


# The lantern: panes 0.28 by 0.4 by 0.28 round its middle, iron at its foot, its corners and
# round its top (a frame, so the glass shows from above), and a rod up from a hub over it.
b = Builder()
b.box((-0.14, -0.2, -0.14), (0.14, 0.2, 0.14), 0)
b.frame(0.17, 0.2, 0.235, 0.035, 1)
b.box((-0.03, 0.235, -0.03), (0.03, 0.26, 0.03), 1)
for a in (0.0, 1.5708):
    c, s = math.cos(a), math.sin(a)
    b.box((-0.15 * c - 0.01 * s, 0.22, -0.15 * s - 0.01 * c), (0.15 * c + 0.01 * s, 0.235, 0.15 * s + 0.01 * c), 1)
b.box((-0.16, -0.24, -0.16), (0.16, -0.2, 0.16), 1)
for sx in (-1, 1):
    for sz in (-1, 1):
        b.box((sx * 0.155 - 0.015, -0.2, sz * 0.155 - 0.015), (sx * 0.155 + 0.015, 0.2, sz * 0.155 + 0.015), 1)
b.box((-0.012, 0.26, -0.012), (0.012, 0.85, 0.012), 1)
b.make("lantern", [GLASS, IRON])

# The case: a wooden base 0.8 across, glass 0.7 across and 0.55 high on it, an iron rim round
# its top.
b = Builder()
b.box((-0.4, 0.0, -0.4), (0.4, 0.06, 0.4), 1)
b.box((-0.35, 0.06, -0.35), (0.35, 0.61, 0.35), 0)
b.frame(0.36, 0.61, 0.64, 0.03, 2)
b.make("case", [GLASS, WOOD, IRON])

# The candle on the case's base, and its flame above the wick.
b = Builder()
b.cylinder(0.035, 0.06, 0.24, 12, 0)
b.box((-0.003, 0.24, -0.003), (0.003, 0.26, 0.003), 1)
b.make("candle", [WAX, IRON])
b = Builder()
mid, top, low, w = 0.28, 0.33, 0.25, 0.016
ring = [(w * math.cos(2 * math.pi * k / 6), w * math.sin(2 * math.pi * k / 6)) for k in range(6)]
for k in range(6):
    (x0, z0), (x1, z1) = ring[k], ring[(k + 1) % 6]
    b.face([(x0, mid, z0), (x1, mid, z1), (0.0, top, 0.0)], 0)
    b.face([(x1, mid, z1), (x0, mid, z0), (0.0, low, 0.0)], 0)
b.make("flame", [FLAME])

# The fern: seven fronds from its root, each leaning out its own way.
b = Builder()
for k in range(7):
    a = 2 * math.pi * (k + 0.37 * hash01(k, 9)) / 7
    lean = 0.75 + 0.35 * hash01(k, 10)  # radians from upright
    length = 0.55 + 0.2 * hash01(k, 11)
    out = (math.cos(a), 0.0, math.sin(a))
    up = (out[0] * math.sin(lean) * length, math.cos(lean) * length, out[2] * math.sin(lean) * length)
    side = (-out[2] * 0.12, 0.0, out[0] * 0.12)
    b.card((0.0, 0.0, 0.0), up, side, 0)
b.make("fern", [FERN])

# The roots: three cards crossed, hanging 1.3 m from where they grow out.
b = Builder()
for k in range(3):
    a = math.pi * k / 3
    side = (math.cos(a) * 0.3, 0.0, math.sin(a) * 0.3)
    b.card((0.0, -1.3, 0.0), (0.0, 1.3, 0.0), side, 0)
b.make("roots", [ROOTS])

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "props.blend"), compress=False)
