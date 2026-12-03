# Makes brazier.blend beside this file (orbit's prop, 3D slice 2):
#   blender -b --factory-startup --python make_brazier.py
# then tools/blend-export.sh brazier.blend brazier.glb, which is what the build cooks (no build
# needs Blender). A stone pedestal, an iron bowl, a flame that glows; the empty "Flame" is where
# orbit puts the brazier's point light, its custom property ("light": "torch") in the node's
# glTF extras.
import math
import os

import bpy

here = os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)


def material(name, color, metallic, roughness, emission=None, strength=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes.get("Principled BSDF")
    b.inputs["Base Color"].default_value = (*color, 1.0)
    b.inputs["Metallic"].default_value = metallic
    b.inputs["Roughness"].default_value = roughness
    if emission:
        b.inputs["Emission Color"].default_value = (*emission, 1.0)
        b.inputs["Emission Strength"].default_value = strength
    return m


stone = material("BrazierStone", (0.42, 0.39, 0.35), 0.0, 0.85)
iron = material("BrazierIron", (0.18, 0.17, 0.16), 1.0, 0.45)
fire = material("BrazierFlame", (1.0, 0.45, 0.1), 0.0, 1.0, (1.0, 0.42, 0.08), 2.5)

# Blender is z up (the exporter turns it to glTF's y up). The pedestal: a bevelled octagonal
# column on a square foot, stone.
bpy.ops.mesh.primitive_cube_add(size=1.0, location=(0.0, 0.0, 0.1))
foot = bpy.context.active_object
foot.name = "Foot"
foot.scale = (0.7, 0.7, 0.2)
bpy.ops.mesh.primitive_cylinder_add(vertices=8, radius=0.22, depth=0.9, location=(0.0, 0.0, 0.65), rotation=(0.0, 0.0, math.pi / 8))
column = bpy.context.active_object
column.name = "Column"
for o in (foot, column):
    o.data.materials.append(stone)
    bev = o.modifiers.new("Bevel", "BEVEL")
    bev.width = 0.03
    bev.segments = 2

# The bowl: a cone opened upward, iron.
bpy.ops.mesh.primitive_cone_add(vertices=16, radius1=0.18, radius2=0.45, depth=0.3, location=(0.0, 0.0, 1.25), end_fill_type="TRIFAN")
bowl = bpy.context.active_object
bowl.name = "Bowl"
bowl.data.materials.append(iron)
bpy.ops.object.shade_smooth()

# The flame: a stretched icosphere, glowing.
bpy.ops.mesh.primitive_ico_sphere_add(subdivisions=2, radius=0.25, location=(0.0, 0.0, 1.5))
flame = bpy.context.active_object
flame.name = "FlameMesh"
flame.scale = (1.0, 1.0, 1.6)
flame.data.materials.append(fire)
bpy.ops.object.shade_smooth()

# Where the light goes.
bpy.ops.object.empty_add(type="PLAIN_AXES", location=(0.0, 0.0, 1.6))
mark = bpy.context.active_object
mark.name = "Flame"
mark["light"] = "torch"

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "brazier.blend"), compress=True)
