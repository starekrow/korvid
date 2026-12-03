-- Outer engine: colliders in 3D (docs/PRDs/3D-Slice-3-PRD.md). A Collider3 beside a
-- Transform3 is a sphere, a capsule or a box that is a sensor or a solid; overlaps between
-- them are Overlap3Begin and Overlap3End events, and rays, casts and overlap queries run
-- over the colliders as they stand. It knows nothing of levels, models or rendering.
module "collision3" {
  deps          = { "core", "math", "scene3" },
  engine_module = true,
}
