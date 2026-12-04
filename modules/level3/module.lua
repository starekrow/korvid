-- Outer engine: levels in 3D (docs/PRDs/3D-Slice-3-PRD.md). A cooked level (.lok) as an
-- asset that `level` loads: its models loaded with it, its pieces spawned as still rows, its
-- static world installed in collision3, its lights as rows, its entities handed to the game.
-- In a dev build a level whose file changes is loaded again.
module "level3" {
  deps          = { "core", "math", "asset", "level", "scene", "scene3", "mesh3", "model3", "light3", "collision3", "lok" },
  engine_module = true,
  test_deps     = { "sprite", "debug3" },
}
