-- Outer engine: the 3D transform and its hierarchy. Transform3 is a ktable's 3D placement,
-- with a previous-tick copy for interpolation; Local3 and scene's Parent make an entity a
-- child of any entity with a Transform3, and "scene3.compose" writes the children's world
-- transforms in depth order at the end of every tick, after scene.compose. It knows nothing
-- of rendering: collision uses it with no renderer (docs/PRDs/3D-Slice-1-PRD.md).
module "scene3" {
  deps          = { "core", "math", "scene" },
  engine_module = true,
}
