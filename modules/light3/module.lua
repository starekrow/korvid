-- Outer engine: point lights as components (3D slice 2). The Light3 component beside a
-- Transform3 makes a row of any ktable a point light; "light3.extract", once a frame, turns
-- what changed into render3's Light3Deltas, as mesh3 does for meshes. The view's own light
-- (the ambient, directional lights) is View3's, through camera3.
module "light3" {
  deps          = { "core", "math", "scene3", "render3" },
  engine_module = true,
  test_deps     = { "sprite", "scene" },
}
