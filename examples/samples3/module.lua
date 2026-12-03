-- 3D slice 2's sample content, as a module so its assets/ cooks into the tree of every program
-- that links it (the gallery, the viewer): the glTF sample models about materials (each with its
-- license; SciFiHelmet fetched by fetch-scifihelmet.sh). The .blend made by script lives with
-- goldberg's tests (tools/goldberg/tests/blend), so no build here needs Blender.
-- Asset paths are samples3/<Model>/<Model>.mok. No code.
module "samples3" {
  deps = { "core" },
}
