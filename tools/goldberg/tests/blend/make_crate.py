# Makes crate.blend beside this file (goldberg's test data, tools/goldberg/tests/blend) (3D slice 2: the blend converter's test model):
#   blender -b --factory-startup --python make_crate.py
# A bevelled box with a principled material, a checker image texture packed into the file, and a
# custom property ("spawn": "crate") that reaches the .mok's node as glTF extras.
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

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "crate.blend"), compress=False)
