# Makes crypt.blend beside this file: warren's third map, a level saved whole from Blender
# as a glTF scene (3D slice 3), not laid out in Tiled from the kit.
#   blender -b --factory-startup --python make_crypt.py
# then, from the repository's root, the .glb the build cooks (a rule types it level3.scene):
#   BLENDER=... tools/blend-export.sh examples/warren/assets/maps/crypt.blend examples/warren/assets/maps/crypt.glb
#
# A room 12 m by 10, walled round, with a doorway in its east wall back to the deep. At its
# west end a platform half a meter up, reached by two steps, with an altar on it; a tomb in
# the middle and four pillars round it; three torches.
#
# By the level cook's conventions (tools/goldberg/README.md): a drawn object is a piece of
# the level; a child named *_col is its collider (`collider = "box"`, on the layer "world");
# an object with a `class` property is an entity, its other properties the entity's and its
# mesh's bounds its size, and is neither drawn nor solid; a point light is a light. The
# entities are warren's: the spawn point the deep's door leads to (`from_deep`), the trigger
# that leads back (`to_deep`, with `to` and `entry` as the Tiled maps' triggers have them),
# and two urns of class "prop" to pick.
#
# Written in glTF's axes (y up, z toward the viewer, which is south) and turned into
# Blender's (z up) as each object is made: (x, y, z) is Blender's (x, -z, y).
import math
import os

import bpy

here = os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.name = "crypt"
scene["name"] = "The crypt"


def material(name, rgb, roughness):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    bsdf = m.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = (rgb[0], rgb[1], rgb[2], 1.0)
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = 0.0
    return m


STONE = material("crypt.stone", (0.27, 0.27, 0.29), 0.9)
WALL = material("crypt.wall", (0.42, 0.4, 0.38), 0.85)
BONE = material("crypt.bone", (0.66, 0.62, 0.52), 0.6)
IRON = material("crypt.iron", (0.08, 0.08, 0.09), 0.5)

# A box's faces, counter-clockwise from outside; corner i is (x high if i & 1, y high if i & 2, z high if i & 4).
BOX_FACES = [(0, 4, 6, 2), (1, 3, 7, 5), (0, 1, 5, 4), (2, 6, 7, 3), (0, 2, 3, 1), (4, 5, 7, 6)]


def box_verts(lo, hi):
    return [(hi[0] if i & 1 else lo[0], hi[1] if i & 2 else lo[1], hi[2] if i & 4 else lo[2]) for i in range(8)]


def mesh_object(name, verts, faces, mat=None, parent=None):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([(x, -z, y) for (x, y, z) in verts], [], faces)
    mesh.update()
    ob = bpy.data.objects.new(name, mesh)
    scene.collection.objects.link(ob)
    ob.parent = parent
    if mat is not None:
        mesh.materials.append(mat)
    return ob


def solid(name, lo, hi, mat):
    """A box that is drawn, and the same box as its collider."""
    ob = mesh_object(name, box_verts(lo, hi), BOX_FACES, mat)
    col = mesh_object(name + "_col", box_verts(lo, hi), BOX_FACES, parent=ob)
    col["collider"] = "box"
    col["layer"] = "world"


def entity(name, cls, at, size=None, **props):
    """An entity: an empty at `at`, or a box of `size` centered there (its bounds are its size)."""
    if size:
        h = [s * 0.5 for s in size]
        ob = mesh_object(name, box_verts((at[0] - h[0], at[1] - h[1], at[2] - h[2]), (at[0] + h[0], at[1] + h[1], at[2] + h[2])), BOX_FACES)
    else:
        ob = bpy.data.objects.new(name, None)
        scene.collection.objects.link(ob)
        ob.location = (at[0], -at[2], at[1])
    ob["class"] = cls
    for k, v in props.items():
        ob[k] = v


def torch(name, at, watts):
    """A point light. The exporter turns watts into candela as a lamp's are (683 lumens a
    watt, over 4 pi): 1.1 W is 60 cd, the Tiled maps' torches."""
    light = bpy.data.lights.new(name, "POINT")
    light.energy = watts
    light.color = (1.0, 0.69, 0.44)
    light.shadow_soft_size = 0.1
    ob = bpy.data.objects.new(name, light)
    scene.collection.objects.link(ob)
    ob.location = (at[0], -at[2], at[1])


H = 2.4  # the walls' height
solid("floor", (-6, -0.2, -5), (6, 0, 5), STONE)
solid("wall_north", (-6, 0, -5), (6, H, -4.8), WALL)
solid("wall_south", (-6, 0, 4.8), (6, H, 5), WALL)
solid("wall_west", (-6, 0, -4.8), (-5.8, H, 4.8), WALL)
# The east wall, with a doorway 1 m wide and 2 m high, an iron gate shut behind it.
solid("wall_east_n", (5.8, 0, -4.8), (6, H, -0.5), WALL)
solid("wall_east_s", (5.8, 0, 0.5), (6, H, 4.8), WALL)
solid("lintel", (5.8, 2.0, -0.5), (6, H, 0.5), WALL)
solid("gate", (6.0, 0, -0.6), (6.1, 2.1, 0.6), IRON)
# The platform at the west end, half a meter up, by two steps of a quarter meter.
solid("platform", (-5.8, 0, -2.5), (-3.5, 0.5, 2.5), STONE)
solid("step", (-3.5, 0, -1.5), (-3.0, 0.25, 1.5), STONE)
solid("altar", (-5.3, 0.5, -0.7), (-4.5, 1.4, 0.7), BONE)
solid("tomb", (-1.1, 0, -0.5), (1.1, 0.8, 0.5), BONE)
for i, (x, z) in enumerate(((-2.5, -2.5), (2.5, -2.5), (-2.5, 2.5), (2.5, 2.5))):
    solid("pillar_%d" % i, (x - 0.3, 0, z - 0.3), (x + 0.3, H, z + 0.3), WALL)

entity("from_deep", "spawn", (4.0, 0.0, 0.0))
entity("to_deep", "trigger", (5.4, 1.1, 0.0), size=(0.8, 2.2, 2.0), to="deep", entry="from_crypt")
entity("urn_a", "prop", (0.0, 0.35, 3.4), size=(0.6, 0.7, 0.6))
entity("urn_b", "prop", (-4.2, 0.8, 1.6), size=(0.5, 0.6, 0.5))

torch("torch_altar", (-5.4, 2.0, -1.8), 1.1)
torch("torch_north", (0.0, 2.0, -4.4), 1.1)
torch("torch_door", (5.4, 2.0, 2.6), 1.1)

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "crypt.blend"), compress=False)
