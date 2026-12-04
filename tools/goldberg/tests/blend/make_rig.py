# Makes rig.blend beside this file (goldberg's test data, tools/goldberg/tests/blend) (3D slice 4:
# the blend converter's skinned test model):
#   blender -b --factory-startup --python make_rig.py
# A column a meter and a half tall, four rings of eight corners, skinned to an armature of three
# bones up its middle (root, mid, top), each ring weighted to the bones beside it; and two
# actions on the armature: "sway" (mid turning about x and back, 24 frames) and "hop" (root
# rising and falling, 12 frames). Both kept by a fake user, so the exporter has them to export.
import math
import os

import bpy

here = os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.fps = 24

# The armature: three bones end to end along z (Blender's up).
arm_data = bpy.data.armatures.new("Rig")
arm = bpy.data.objects.new("Rig", arm_data)
scene.collection.objects.link(arm)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode="EDIT")
bones = []
for i, name in enumerate(("root", "mid", "top")):
    b = arm_data.edit_bones.new(name)
    b.head = (0.0, 0.0, 0.5 * i)
    b.tail = (0.0, 0.0, 0.5 * (i + 1))
    if bones:
        b.parent = bones[-1]
        b.use_connect = True
    bones.append(b)
bpy.ops.object.mode_set(mode="OBJECT")

# The column: rings at z = 0, 0.5, 1, 1.5; a cap at each end.
verts, faces = [], []
for r in range(4):
    for k in range(8):
        a = 2.0 * math.pi * k / 8.0
        verts.append((0.15 * math.cos(a), 0.15 * math.sin(a), 0.5 * r))
for r in range(3):
    for k in range(8):
        a, b = r * 8 + k, r * 8 + (k + 1) % 8
        faces.append((a, b, b + 8, a + 8))
faces.append(tuple(range(7, -1, -1)))
faces.append(tuple(range(24, 32)))
mesh = bpy.data.meshes.new("Column")
mesh.from_pydata(verts, [], faces)
mesh.update()
col = bpy.data.objects.new("Column", mesh)
scene.collection.objects.link(col)
col.parent = arm
mat = bpy.data.materials.new("column")
mat.use_nodes = True
mat.node_tree.nodes.get("Principled BSDF").inputs["Base Color"].default_value = (0.6, 0.5, 0.3, 1.0)
mesh.materials.append(mat)
# Weights by ring: the bottom all root, then root and mid, mid and top, the top all top.
groups = {n: col.vertex_groups.new(name=n) for n in ("root", "mid", "top")}
by_ring = [{"root": 1.0}, {"root": 0.5, "mid": 0.5}, {"mid": 0.6, "top": 0.4}, {"top": 1.0}]
for r, ws in enumerate(by_ring):
    for n, w in ws.items():
        groups[n].add([r * 8 + k for k in range(8)], w, "REPLACE")
mod = col.modifiers.new("Armature", "ARMATURE")
mod.object = arm


def action(name, frames, key):
    """An action on the armature, keyed by key(pose_bones, frame) at each frame listed."""
    arm.animation_data_create()
    act = bpy.data.actions.new(name)
    act.use_fake_user = True
    arm.animation_data.action = act
    for f in frames:
        scene.frame_set(f)
        key(arm.pose.bones, f)
    for pb in arm.pose.bones:  # back to rest between actions
        pb.location = (0.0, 0.0, 0.0)
        pb.rotation_quaternion = (1.0, 0.0, 0.0, 0.0)
    return act


def sway(pb, f):
    m = pb["mid"]
    m.rotation_mode = "QUATERNION"
    angle = 0.5 * math.sin(2.0 * math.pi * (f - 1) / 24.0)
    m.rotation_quaternion = (math.cos(angle / 2.0), math.sin(angle / 2.0), 0.0, 0.0)
    m.keyframe_insert("rotation_quaternion", frame=f)


def hop(pb, f):
    r = pb["root"]
    r.location = (0.0, 0.3 * math.sin(math.pi * (f - 1) / 12.0), 0.0)  # a bone's y is along it: up
    r.keyframe_insert("location", frame=f)


action("sway", (1, 7, 13, 19, 25), sway)
action("hop", (1, 7, 13), hop)
arm.animation_data.action = None
scene.frame_set(1)

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(here, "rig.blend"), compress=False)
