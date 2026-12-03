-- The engine's cooked level formats, as plain functions over bytes (3D slice 3). For now the
-- baked static collision (static3): triangles and convex hulls with a layer and a surface
-- word each, under a BVH built by the cook, read in place and asked by rays, casts and boxes.
-- goldberg writes it and collision3 reads it. The level file (.lok) and the navmesh file
-- (.nok) join it. Shared as mok is: no engine state, no I/O.
module "lok" {
  deps = { "core", "math" },
}
