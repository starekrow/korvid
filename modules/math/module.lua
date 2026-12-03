module "math" {
  deps = { "core" },
  -- The 3D functions compile alone, out of the unity file, so a 2D program that calls
  -- none of them links none of them (docs/design/render3-seam.md).
  codegen_sources = { alone = { "src/space3.cc", "src/collide3.cc" } },
}
