-- A small Diablo-like scene made in C++ (3D slice 1): a ground, walls and pillars of boxes, a
-- player stacked from shapes and moved by the arrows in the sim, a camera following it at a
-- fixed angle, a moon on a parented chain circling it, a sprite backdrop below the world and
-- a sprite HUD above it. --demo walks a scripted path; --bench N adds N moving instances.
module "orbit" {
  output        = "exe",
  engine_module = true,
  deps   = { "core", "platform", "platform_hid", "math", "render", "render3", "sprite", "scene", "scene3", "mesh3", "camera3", "debug3", "frameloop", "light3", "model3", "particle3", "decal3" },
}
