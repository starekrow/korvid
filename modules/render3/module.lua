-- The 3D render interface (docs/PRDs/3D-Slice-1-PRD.md): meshes, unlit materials, instances
-- by delta, the view, the world target. Like render it knows nothing of ktables. Each
-- backend's 3D half is in that backend's own sources, compiled alone; this module's
-- startup installs it (r3_install), so a program that does not link render3 links none of
-- it (docs/design/render3-seam.md).
module "render3" {
  deps          = { "core", "math", "render" },
  engine_module = true,
  -- The 3D path's shaders (cull3, mesh3, sky3, composite3), compiled by the bound shader compiler
  -- into bin/shaders/ beside render's. The CPU renderer draws 3D in its own code.
  tools         = { ["shader-compile"] = { install = "shaders", skip_rules = { "shader_cpu" } } },
}
