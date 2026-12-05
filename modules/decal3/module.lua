-- Outer engine: decals (docs/PRDs/3D-Slice-5-PRD.md, "Decals"). A box in the world that projects a
-- texture onto the opaque surfaces inside it: a row's Decal3 at its Transform3, decals spawned under
-- a cap (scorch marks, footprints), and blob shadows under rows with BlobShadow3; cosmetic
-- throughout. "decal3.draw", once a frame, hands them all to the renderer (renderer3_decals).
module "decal3" {
  deps          = { "core", "math", "scene3", "render", "render3" },
  engine_module = true,
}
