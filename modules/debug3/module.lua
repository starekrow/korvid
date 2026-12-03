-- Debug drawing in 3D (docs/PRDs/3D-Slice-1-PRD.md): lines, boxes, spheres, capsules, axes,
-- arrows, a grid, a frustum, drawn after the composite, tested against the world's depth or
-- on top. From the sim a shape lasts until the next tick's are in; from a Frame system, one
-- frame. Dev and debug builds only: in a ship build every call is an empty inline and the
-- module is its record alone (docs/principles.md, 7).
module "debug3" {
  deps          = { "core", "math", "render3" },
  engine_module = true,
}
