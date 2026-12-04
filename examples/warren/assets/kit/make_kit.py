# Makes kit.blend beside this file: warren's dungeon kit (3D slice 3).
#   blender -b --factory-startup --python make_kit.py
# then, from the repository's root, the .glb the build cooks and the tileset Tiled reads:
#   BLENDER=... tools/blend-export.sh examples/warren/assets/kit/kit.blend examples/warren/assets/kit/kit.glb
#   build/<target>/bin/viewer3 examples/warren/assets/kit/kit.glb --tileset
#
# A kit is a scene whose top-level objects are the pieces. Each piece here is an empty with
# its parts under it, modeled around its cell's center on the floor: a cell is 2 m, so a
# piece fills x and z from -1 to 1 and its floor's top is at y = 0. Where a piece's empty
# sits in this scene (3 m apart in a row) is only for looking at them in Blender.
#
# Colliders by the convention (tools/goldberg/README.md): a part named *_col is a collider of
# its piece and is not drawn; `collider` says its shape. Boxes here, which a level's cook
# bakes as hulls, and the ramp's own triangles ("visual"). All on the layer "world".
#
# Written in glTF's axes (y up, z toward the viewer, which is south on a map) and turned into
# Blender's (z up) as each mesh is made: (x, y, z) is Blender's (x, -z, y).
import os

import bpy

here = os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)


def material(name, rgb, roughness):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    bsdf = m.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = (rgb[0], rgb[1], rgb[2], 1.0)
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = 0.0
    return m


STONE = material("warren.stone", (0.33, 0.31, 0.29), 0.9)
WALL = material("warren.wall", (0.5, 0.46, 0.4), 0.85)
WOOD = material("warren.wood", (0.42, 0.27, 0.14), 0.7)
TRIM = material("warren.trim", (0.62, 0.58, 0.5), 0.6)

# A box's faces, counter-clockwise from outside; corner i is (x high if i & 1, y high if i & 2, z high if i & 4).
BOX_FACES = [(0, 4, 6, 2), (1, 3, 7, 5), (0, 1, 5, 4), (2, 6, 7, 3), (0, 2, 3, 1), (4, 5, 7, 6)]


def mesh_object(name, parent, verts, faces, mat=None):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([(x, -z, y) for (x, y, z) in verts], [], faces)
    mesh.update()
    ob = bpy.data.objects.new(name, mesh)
    bpy.context.scene.collection.objects.link(ob)
    ob.parent = parent
    if mat is not None:
        mesh.materials.append(mat)
    return ob


def box_verts(lo, hi):
    return [(hi[0] if i & 1 else lo[0], hi[1] if i & 2 else lo[1], hi[2] if i & 4 else lo[2]) for i in range(8)]


def part(piece, name, lo, hi, mat):
    """A box that is drawn, and the same box as its collider."""
    mesh_object(name, piece, box_verts(lo, hi), BOX_FACES, mat)
    col = mesh_object(name + "_col", piece, box_verts(lo, hi), BOX_FACES)
    col["collider"] = "box"
    col["layer"] = "world"


pieces = []


def piece(name):
    ob = bpy.data.objects.new(name, None)
    bpy.context.scene.collection.objects.link(ob)
    ob.location = (3.0 * len(pieces), 0.0, 0.0)
    pieces.append(ob)
    return ob


def floor(p):
    part(p, p.name + "_slab", (-1, -0.2, -1), (1, 0, 1), STONE)


WALL_H = 2.4

p = piece("floor")
floor(p)

p = piece("wall")  # a floor with a wall along its north edge
floor(p)
part(p, "wall_north", (-1, 0, -1), (1, WALL_H, -0.8), WALL)

p = piece("corner")  # walls along its north and west edges
floor(p)
part(p, "corner_north", (-1, 0, -1), (1, WALL_H, -0.8), WALL)
part(p, "corner_west", (-1, 0, -0.8), (-0.8, WALL_H, 1), WALL)

p = piece("door")  # a wall along its north edge with a doorway 1 m wide and 2 m high
floor(p)
part(p, "door_post_west", (-1, 0, -1), (-0.5, WALL_H, -0.8), TRIM)
part(p, "door_post_east", (0.5, 0, -1), (1, WALL_H, -0.8), TRIM)
part(p, "door_lintel", (-0.5, 2.0, -1), (0.5, WALL_H, -0.8), TRIM)

p = piece("stairs")  # four steps of 0.25 up and 0.5 along, rising 1 m to the north
for i in range(4):
    part(p, "stairs_step%d" % i, (-1, -0.2, 1 - 0.5 * (i + 1)), (1, 0.25 * (i + 1), 1 - 0.5 * i), WOOD)

p = piece("ramp")  # 1 m up over the cell, rising to the north: 26.6 degrees
ramp = mesh_object(
    "ramp_wedge", p,
    [(-1, -0.2, 1), (1, -0.2, 1), (-1, 0, 1), (1, 0, 1), (-1, -0.2, -1), (1, -0.2, -1), (-1, 1, -1), (1, 1, -1)],
    [(0, 1, 3, 2), (5, 4, 6, 7), (2, 3, 7, 6), (1, 0, 4, 5), (0, 2, 6, 4), (3, 1, 5, 7)],
    WOOD)
ramp["collider"] = "visual"
ramp["layer"] = "world"

p = piece("pillar")  # a floor with a pillar in its middle
floor(p)
part(p, "pillar_shaft", (-0.3, 0, -0.3), (0.3, WALL_H, 0.3), TRIM)

p = piece("dais")  # a block 1 m high: the upper floor's underside, where stairs and ramps arrive
part(p, "dais_block", (-1, -0.2, -1), (1, 1, 1), STONE)

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "kit.blend"), compress=False)
