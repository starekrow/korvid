-- Outer engine: sprites standing in the 3D world (docs/PRDs/3D-Slice-5-PRD.md, "Billboards").
-- A row with Transform3 (scene3), Sprite (sprite) and Billboard3 is a render3 instance of a
-- quad, turned by the cull to face the camera or about its up axis; "billboard3.extract", once
-- a frame after mesh3's, hands what changed to the renderer. Its material is the sprite's.
module "billboard3" {
  deps          = { "core", "math", "scene3", "sprite", "render", "render3", "mesh3" },
  engine_module = true,
}
