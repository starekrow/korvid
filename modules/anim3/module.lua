-- Outer engine: skeletal clips played on a model, and the poses the sim reads (3D slice 4,
-- docs/PRDs/3D-Slice-4-PRD.md). A model's clips sampled and crossfaded, its joints placed on
-- the engine's math, rows hung at a joint; and each frame, the poses drawn, handed to render3
-- as palettes of joint matrices (skinning itself is the renderer's).
module "anim3" {
  deps          = { "core", "math", "scene3", "model3", "render", "render3" }, -- render3: the poses drawn, as palettes
  engine_module = true,
  test_deps     = { "mok", "platform", "asset", "mesh3", "sprite", "scene" },
}
