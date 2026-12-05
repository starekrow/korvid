-- Outer engine: particles (docs/PRDs/3D-Slice-5-PRD.md, "Particles"). Effects of emitters that
-- spawn, move and fade particles at the frame's rate, drawn as quads in render3's blended list;
-- cosmetic throughout. A library (particle3.h: an effect, its simulation and its output, with no
-- engine) and a module over it (module.h: the Effect3 component, one-shots, the sort's override).
module "particle3" {
  deps          = { "core", "math", "scene3", "render", "render3", "mok", "asset" }, -- mok: the .eok and its .ktex; asset: loading them
  engine_module = true,
}
