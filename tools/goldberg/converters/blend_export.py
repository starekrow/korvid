# goldberg's blend converter (src/model_cook.cc, cook_blend): Blender runs this on a .blend,
#   blender -b --factory-startup <file.blend> --python blend_export.py -- <out.glb>
# and writes the scene as one .glb, with fixed settings so the same .blend always exports the
# same way: Y up, everything visible, materials and textures embedded, custom properties as
# glTF extras (colliders, spawns and the rest for the game), armatures and their actions as
# skins and clips (3D slice 4).
# The .glb is then cooked as any glTF is. This file is GPL's business only in that Blender runs
# it: it imports bpy and is never linked into anything.
import sys

import bpy

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
if len(argv) != 1:
    print("blend_export.py: give the .glb to write after --", file=sys.stderr)
    sys.exit(2)

result = bpy.ops.export_scene.gltf(
    filepath=argv[0],
    export_format="GLB",
    export_yup=True,
    export_apply=True,             # modifiers applied
    export_extras=True,            # custom properties as extras
    export_texcoords=True,
    export_normals=True,
    export_tangents=False,         # the cook makes them where a normal map needs them
    export_materials="EXPORT",
    export_image_format="AUTO",
    export_cameras=False,
    export_lights=True,            # KHR_lights_punctual, kept for model3 to read when asked
    # Armatures and their actions (3D slice 4): every action a clip by its name, sampled at
    # every frame, from time zero, keys kept as sampled (not thinned); the armature's rest
    # pose the bind pose; deforming bones only; every influence, the cook keeping the
    # heaviest four. Each setting said, so another Blender's defaults change nothing here.
    export_skins=True,
    export_def_bones=True,
    export_leaf_bone=False,
    export_all_influences=True,
    export_rest_position_armature=True,
    export_reset_pose_bones=True,
    export_animations=True,
    export_animation_mode="ACTIONS",
    export_merge_animation="ACTION",
    export_anim_single_armature=True,
    export_force_sampling=True,
    export_frame_step=1,
    export_frame_range=False,
    export_anim_slide_to_zero=True,
    export_negative_frame="SLIDE",
    export_optimize_animation_size=False,
    export_bake_animation=False,
    export_current_frame=False,
    export_extra_animations=False,
    export_pointer_animation=False,
    export_morph=False,
    export_morph_animation=False,
    use_selection=False,
    use_visible=False,
)
if "FINISHED" not in result:
    print("blend_export.py: the glTF exporter did not finish: %s" % (result,), file=sys.stderr)
    sys.exit(1)
