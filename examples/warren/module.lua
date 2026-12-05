-- warren (3D slice 3): a small dungeon of three levels, two laid out in Tiled from a kit made in
-- Blender and one saved whole from Blender as a glTF scene, cooked into levels and walked: a
-- capsule with a character controller, moved by the arrows, on floors, up stairs and a ramp,
-- onto a lift, against walls, under the levels' torches; a click on the ground walks it there
-- by the level's navmesh, a click on a crate picks it and the HUD names it, and a doorway is
-- the next level. The torches crackle and the lift hums from where they are (audio3). A save
-- of a map with `goldberg watch` running is the level a moment later, the player where it stood.
-- Since 3D slice 4 the player is drawn as a skinned Mixamo character with a sword in its hand
-- (anim3), idling, walking, running and swinging; the bench's walkers are the same character.
-- Since 3D slice 5 everyone stands on a blob shadow (decal3), --two is split screen with a second
-- hero, Tab shows a minimap whose icons are billboards (billboard3), the torches burn and Q throws a
-- firebolt that leaves sparks and a scorch (particle3, decal3); glass lanterns, a glass case, ferns,
-- roots and grass from Blender's props and billboards.
module "warren" {
  output        = "exe",
  engine_module = true,
  deps   = { "core", "platform", "platform_hid", "math", "render", "render3", "sprite", "scene", "scene3", "mesh3", "camera3", "debug3",
             "frameloop", "light3", "model3", "anim3", "asset", "asset_live", "level", "level3", "collision3", "lok", "nav3", "audio", "audio3", "sprite_text", "dejavu",
             "decal3", "billboard3", "particle3" }, -- asset_live: a save under goldberg watch reloads the level; decal3, billboard3 and particle3 (3D slice 5): blob shadows and scorches, the minimap's icons, the fire and the firebolt
}
