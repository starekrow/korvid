-- Outer engine: navigation (docs/PRDs/3D-Slice-3-PRD.md). A level's navmesh (.nok, baked
-- with the level by the cook) as an asset, and what a game asks of it: the nearest point
-- on it, a path as corners to walk to, how far a straight walk gets. Detour, vendored,
-- under the engine's math. It knows nothing of collision: a path is points.
module "nav3" {
  deps          = { "core", "math", "asset", "lok", "detour", "debug3" }, -- debug3: its drawing, nothing in a ship build
  engine_module = true,
  test_deps     = { "platform", "navbake", "sprite", "scene", "scene3" },
}
