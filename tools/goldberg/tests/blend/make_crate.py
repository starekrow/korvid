# Makes crate.blend beside this file (goldberg's test data, tools/goldberg/tests/blend) (3D slice 2: the blend converter's test model):
#   blender -b --factory-startup --python make_crate.py
# A bevelled box with a principled material, a checker image texture packed into the file, and a
# custom property ("spawn": "crate") that reaches the .mok's node as glTF extras. Two colliders
# by the convention (3D slice 3): a child named Crate_col, which says nothing and so is the hull
# of its vertices, on a layer and a surface by name; and a child with collider = "box".
import os

import bpy

here = os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)

bpy.ops.mesh.primitive_cube_add(size=1.0, location=(0.0, 0.5, 0.0))
crate = bpy.context.active_object
crate.name = "Crate"
crate["spawn"] = "crate"
bevel = crate.modifiers.new("Bevel", "BEVEL")
bevel.width = 0.05
bevel.segments = 2

image = bpy.data.images.new("crate_checker", width=64, height=64)
pixels = []
for y in range(64):
    for x in range(64):
        on = ((x // 8) + (y // 8)) % 2 == 0
        pixels += [0.55, 0.35, 0.15, 1.0] if on else [0.3, 0.18, 0.08, 1.0]
image.pixels = pixels
image.pack()

mat = bpy.data.materials.new("CrateWood")
mat.use_nodes = True
nodes = mat.node_tree.nodes
bsdf = nodes.get("Principled BSDF")
bsdf.inputs["Roughness"].default_value = 0.8
bsdf.inputs["Metallic"].default_value = 0.0
tex = nodes.new("ShaderNodeTexImage")
tex.image = image
mat.node_tree.links.new(tex.outputs["Color"], bsdf.inputs["Base Color"])
crate.data.materials.append(mat)

# The colliders: plain cubes parented to the crate, around it.
bpy.ops.mesh.primitive_cube_add(size=1.0, location=(0.0, 0.5, 0.0))
hull = bpy.context.active_object
hull.name = "Crate_col"
hull["layer"] = "prop"
hull["surface"] = "wood"
hull.parent = crate
hull.matrix_parent_inverse = crate.matrix_world.inverted()
bpy.ops.mesh.primitive_cube_add(size=1.0, location=(0.0, 0.5, 0.0), scale=(1.2, 1.2, 0.2))
lid = bpy.context.active_object
lid.name = "Lid"
lid["collider"] = "box"
lid["layer"] = 4
lid.parent = crate
lid.matrix_parent_inverse = crate.matrix_world.inverted()

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "crate.blend"), compress=False)
