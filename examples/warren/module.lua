-- warren (3D slice 3): a small dungeon laid out in Tiled from a kit made in Blender, cooked
-- into a level, and walked: a capsule with a character controller, moved by the arrows, on
-- floors, up stairs and a ramp, against walls, under the level's torches; a click on the
-- ground walks it there by the level's navmesh, and a click on a crate picks the crate; the torches crackle from where they hang (audio3). A save of the map
-- with `goldberg watch` running is the level a moment later, the player where it stood.
module "warren" {
  output        = "exe",
  engine_module = true,
  deps   = { "core", "platform", "platform_hid", "math", "render", "render3", "sprite", "scene", "scene3", "mesh3", "camera3", "debug3",
             "frameloop", "light3", "model3", "asset", "asset_live", "level", "level3", "collision3", "lok", "nav3", "audio", "audio3" }, -- asset_live: a save under goldberg watch reloads the level
}
