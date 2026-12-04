-- Recast 1.6.0 (vendor/, unchanged; zlib, vendor/License.txt): a navigation mesh from
-- triangles, for the level cook's bake (goldberg; docs/PRDs/3D-Slice-3-PRD.md). Each of its
-- files is compiled alone under src/prelude.h, which gives it the engine's math and sort in
-- place of the platform's, so a bake is the same bytes on every platform; its memory is the
-- engine's once recast_use_engine_memory is called.
module "recast" {
  deps = { "core", "math" },
  -- Out of the unity file, each alone: its files share names, and the prelude's macros are theirs only.
  codegen_sources = { alone = { "src/Recast.cc", "src/RecastAlloc.cc", "src/RecastArea.cc", "src/RecastAssert.cc", "src/RecastContour.cc", "src/RecastFilter.cc", "src/RecastLayers.cc", "src/RecastMesh.cc", "src/RecastMeshDetail.cc", "src/RecastRasterization.cc", "src/RecastRegion.cc", "src/glue.cc" } },
}
