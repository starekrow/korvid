-- The renderer's features in fixed scenes, each drawn and kept as a screenshot, so two
-- backends (or one backend before and after a change) can be compared picture by picture
-- with kvimagetool. It drives the render interface directly: no sim, no frame loop,
-- nothing that depends on a platform's libm, so the pictures differ only where the GPUs do.
module "gallery" {
  output        = "exe",
  deps          = { "core", "math", "platform", "platform_hid", "render", "render3", "mesh3", "debug3", "image", "patherizer", "mok", "lok", "model3", "anim3", "particle3", "decal3", "samples3" }, -- image: its tests read the pictures back
  tools         = { ["shader-compile"] = { install = "shaders" } },
  engine_module = true,
  test_files    = { "examples/gallery/references/cpu", "examples/gallery/references/cpu-none", "examples/gallery/references/cpu-fast", "examples/gallery/references/vulkan" }, -- what its tests compare with
}
