-- Detour 1.6.0 (vendor/, unchanged; zlib, vendor/License.txt): a navigation mesh's data
-- made from Recast's polygons (the cook) and asked for paths (nav3, at runtime;
-- docs/PRDs/3D-Slice-3-PRD.md). Each of its files is compiled alone under src/prelude.h,
-- which gives it the engine's math and sort in place of the platform's, so its answers are
-- the same on every platform; its memory is the engine's once detour_use_engine_memory is
-- called.
module "detour" {
  deps = { "core", "math" },
  -- Out of the unity file, each alone: its files share names, and the prelude's macros are theirs only.
  codegen_sources = { alone = { "src/DetourAlloc.cc", "src/DetourAssert.cc", "src/DetourCommon.cc", "src/DetourNavMesh.cc", "src/DetourNavMeshBuilder.cc", "src/DetourNavMeshQuery.cc", "src/DetourNode.cc", "src/glue.cc" } },
}
