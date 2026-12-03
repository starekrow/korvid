-- Outer engine: models cooked by goldberg (.mok and their .ktex textures; 3D slice 2), made into
-- render3's meshes, materials and textures, and spawned into ktables as scene3's rows with
-- mesh3's components. Its core (model3_build) works on bytes, for a program outside the
-- schedule (the gallery); its asset layer (model3_load) reads them through the asset module.
module "model3" {
  deps          = { "core", "math", "mok", "asset", "render", "render3", "scene", "scene3", "mesh3" },
  engine_module = true,
  test_deps     = { "sprite" },
}
