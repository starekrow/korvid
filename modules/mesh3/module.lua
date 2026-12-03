-- Outer engine: meshes drawn the way sprites are. The Mesh3 component beside a Transform3
-- makes a row of any ktable a mesh instance; "mesh3.extract", once a frame, turns what changed
-- into render3's Mesh3Deltas and hands them to the renderer. The shape builders make meshes
-- in code (docs/PRDs/3D-Slice-1-PRD.md).
module "mesh3" {
  deps          = { "core", "math", "scene3", "render3" },
  engine_module = true,
}
