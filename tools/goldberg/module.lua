-- goldberg: the asset orchestrator. Watches a game's asset roots, solves what each file
-- is and what is done with it from .berg rule files, and cooks them into an output tree.
-- An engine tool: C++ primitives here (src/), the application in Lua (lua/), read at
-- start from the source tree. docs/PRDs/Goldberg-Master-PRD.md.
module "goldberg" {
  output        = "exe",
  platforms     = { "host" },
  publish       = true, -- on the path through kormake link tools
  deps          = { "core", "platform", "cli", "tool", "lua", "script", "math", "kimb", "kim", "svg",
                    "platform_hid", "render", "asset", "asset_live", "krome", "frameloop", -- the window (--window)
                    "mok", "lok", "tilemap", "navbake", "cgltf", "meshopt", "mikktspace", "image" }, -- the model and level cooks (src/model_cook.cc)
  engine_module = true,
  -- stb_image's file, out of the unity file: cl reports its unused statics at the end of whatever file holds it.
  codegen_sources = { alone = { "src/jpeg.cc" } },
}
