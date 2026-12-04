# Mixamo's FBX files made one .blend (3D slice 4): a character, and clips downloaded for it
# "without skin", each made an action of the character's armature by the name given, the
# textures scaled down, saved for goldberg's blend converter (or tools/blend-export.sh).
# FBX stays out of the engine: this is a tool Blender runs, not a converter goldberg calls.
#
#   blender -b --factory-startup --python tools/mixamo-import.py -- \
#       --out hero.blend [--texture-size 1024] Ch39_nonPBR.fbx idle=idle.fbx walk=walking.fbx ...
#
# What it does to them:
#   - The character's own action (Mixamo's two-frame T-pose) is dropped: its rest is the bind.
#   - Each clip's armature must have the character's bones (the same names): a clip made
#     for another character is refused, not bent to fit.
#   - Root motion is taken out: the hips' travel over the clip (first key to last, along the
#     two axes that are level in the world) is subtracted, the sway about it kept, so a walk
#     walks in place and loops where it starts. The game moves the character.
#   - Images bigger than --texture-size on a side are scaled to it (keeping their aspect) and
#     packed into the .blend as PNG.
# Each action is kept by a fake user and its frame range set to its keys, so the exporter
# writes every one as a clip of that name.
import os
import sys

import bpy

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []


def fail(msg):
    print("mixamo-import: " + msg, file=sys.stderr)
    sys.exit(1)


out, size, character, clips = None, 1024, None, []
i = 0
while i < len(argv):
    a = argv[i]
    if a == "--out" and i + 1 < len(argv):
        out = os.path.abspath(argv[i + 1]); i += 2; continue
    if a == "--texture-size" and i + 1 < len(argv):
        size = int(argv[i + 1]); i += 2; continue
    if "=" in a:
        name, path = a.split("=", 1)
        clips.append((name, os.path.abspath(path)))
    elif character is None:
        character = os.path.abspath(a)
    else:
        fail("two characters given: '%s' and '%s'" % (character, a))
    i += 1
if not out or not character:
    fail("usage: -- --out <file.blend> [--texture-size N] <character.fbx> [name=clip.fbx ...]")


def import_fbx(path):
    """The objects an FBX import adds."""
    if not os.path.isfile(path):
        fail("no file '%s'" % path)
    before = set(bpy.data.objects)
    bpy.ops.import_scene.fbx(filepath=path, use_anim=True, ignore_leaf_bones=True,
                             automatic_bone_orientation=False, use_custom_normals=True)
    return [o for o in bpy.data.objects if o not in before]


def armature_of(objects, path):
    arms = [o for o in objects if o.type == "ARMATURE"]
    if len(arms) != 1:
        fail("'%s': %d armatures, not one" % (path, len(arms)))
    return arms[0]


# Nothing but what the files bring.
bpy.ops.wm.read_factory_settings(use_empty=True)

hero_objects = import_fbx(character)
hero = armature_of(hero_objects, character)
hero.name = "hero"
if hero.animation_data and hero.animation_data.action:
    dropped = hero.animation_data.action
    hero.animation_data.action = None
    bpy.data.actions.remove(dropped)
bones = {b.name for b in hero.data.bones}


def hips_axes(arm):
    """The hips' location channels that are level in the world (two of the three)."""
    hips = arm.data.bones.get("mixamorig:Hips")
    if hips is None:
        fail("the character has no 'mixamorig:Hips'")
    basis = arm.matrix_world.to_3x3() @ hips.matrix_local.to_3x3()
    up = max(range(3), key=lambda k: abs(basis.col[k].z))
    return [k for k in range(3) if k != up]


level = hips_axes(hero)

for name, path in clips:
    objects = import_fbx(path)
    arm = armature_of(objects, path)
    missing = bones - {b.name for b in arm.data.bones}
    if missing:
        fail("'%s': not made for this character (%d of its bones missing, '%s' among them)" % (path, len(missing), sorted(missing)[0]))
    act = arm.animation_data.action if arm.animation_data else None
    if act is None:
        fail("'%s': no action" % path)
    arm.animation_data.action = None
    for o in objects:
        bpy.data.objects.remove(o, do_unlink=True)

    act.name = name
    act.use_fake_user = True
    # Root motion out: along each level axis, the hips' travel from the first key to the
    # last, subtracted in proportion to the time.
    curves = []
    for layer in getattr(act, "layers", []):
        for strip in layer.strips:
            for bag in strip.channelbags:
                curves.extend(bag.fcurves)
    if not curves and hasattr(act, "fcurves"):
        curves = list(act.fcurves)
    for fc in curves:
        if fc.data_path == 'pose.bones["mixamorig:Hips"].location' and fc.array_index in level:
            keys = fc.keyframe_points
            if len(keys) < 2:
                continue
            t0, v0 = keys[0].co
            t1, v1 = keys[-1].co
            for k in keys:
                d = (v1 - v0) * (k.co[0] - t0) / (t1 - t0) if t1 > t0 else 0.0
                k.co[1] -= d
                k.handle_left[1] -= d
                k.handle_right[1] -= d
            fc.update()
    lo, hi = act.frame_range
    act.use_frame_range = True
    act.frame_start, act.frame_end = lo, hi
    # Bound to the hero, so the exporter finds it the hero's.
    if hero.animation_data is None:
        hero.animation_data_create()
    hero.animation_data.action = act
    if hasattr(hero.animation_data, "action_slot") and hero.animation_data.action_slot is None and len(act.slots):
        hero.animation_data.action_slot = act.slots[0]
    hero.animation_data.action = None
    print("mixamo-import: %s: frames %d to %d" % (name, lo, hi))

# Materials made plain: Mixamo's non-PBR ones bring a specular and a glossiness map, which
# the exporter reads as metal and roughness (half metal, gloss as roughness: a shiny tin
# figure). Only the colour and the normal map are kept; the surface is not metal, of one
# roughness.
for mat in bpy.data.materials:
    if mat.node_tree is None:
        continue
    for node in mat.node_tree.nodes:
        if node.type != "BSDF_PRINCIPLED":
            continue
        for socket in ("Metallic", "Roughness", "Specular IOR Level", "Specular Tint"):
            inp = node.inputs.get(socket)
            if inp is None:
                continue
            for link in list(inp.links):
                mat.node_tree.links.remove(link)
        node.inputs["Metallic"].default_value = 0.0
        node.inputs["Roughness"].default_value = 0.7
        node.inputs["Specular IOR Level"].default_value = 0.5
        node.inputs["Specular Tint"].default_value = (1.0, 1.0, 1.0, 1.0)
    # Image nodes left feeding nothing go, and their images with them.
    for node in list(mat.node_tree.nodes):
        if node.type == "TEX_IMAGE" and not any(o.links for o in node.outputs):
            mat.node_tree.nodes.remove(node)
for img in list(bpy.data.images):
    if img.users == 0:
        bpy.data.images.remove(img)

# Textures scaled down and packed.
for img in bpy.data.images:
    if img.size[0] == 0:
        continue
    w, h = img.size
    if max(w, h) > size:
        k = size / max(w, h)
        img.scale(max(1, round(w * k)), max(1, round(h * k)))
    img.file_format = "PNG"
    img.pack()
    print("mixamo-import: image %s: %dx%d" % (img.name, img.size[0], img.size[1]))

bpy.ops.wm.save_as_mainfile(filepath=out, compress=True)
print("mixamo-import: wrote %s" % out)
