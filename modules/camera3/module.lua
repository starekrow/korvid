-- Outer engine: the 3D camera. The Camera3 resource the sim moves, resolved once a frame at
-- the frame's alpha into render3's View3; following an entity with an offset (the
-- Diablo-like camera); orbiting a point; and in dev and debug builds a free camera that
-- flies at render rate and that the sim never sees (docs/PRDs/3D-Slice-1-PRD.md).
module "camera3" {
  deps          = { "core", "math", "scene3", "render3", "platform_hid" },
  engine_module = true,
}
