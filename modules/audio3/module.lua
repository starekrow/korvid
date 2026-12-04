-- Outer engine: sounds at a place (docs/PRDs/3D-Slice-3-PRD.md). A listener, and sounds at
-- a point or on an entity: distance and direction turned into a voice's volume and pan,
-- through audio's voices. No renderer, no collision.
module "audio3" {
  deps          = { "core", "math", "scene3", "asset", "audio" },
  engine_module = true,
  test_deps     = { "platform", "platform_audio", "sprite", "scene" },
}
