-- Outer engine: skeletal clips played on a model, and the poses the sim reads (3D slice 4,
-- docs/PRDs/3D-Slice-4-PRD.md). A model's clips sampled and crossfaded, its joints placed on
-- the engine's math, rows hung at a joint. No renderer: drawing a skin is render3's.
module "anim3" {
  deps          = { "core", "math", "scene3", "model3" },
  engine_module = true,
  test_deps     = { "mok", "platform", "asset", "mesh3", "sprite", "scene" },
}
