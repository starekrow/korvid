-- The navmesh bake (3D slice 3): a level's static collision through Recast into one Detour
-- navmesh, as a .nok. A cook's, kept apart from goldberg so that a test can bake a level it
-- made in code; no game links it.
module "navbake" {
  deps = { "core", "math", "lok", "recast", "detour" },
}
