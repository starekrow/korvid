-- The model viewer (3D slice 2, TM17): a source (.blend, .gltf, .glb) or a cooked .mok, shown
-- lit and live. For a source it runs goldberg's watch on the source's folder into a work tree
-- of its own, mounts that tree, and loads the model again each time the cook writes it. A
-- panel in Krome: the light, fog, sky, tonemap, exposure, MSAA, the debug views, the model's
-- statistics, its node tree and its materials; a model's clips played, stepped and crossfaded,
-- its skeleton drawn (3D slice 4); an Effekseer effect (.efkefc) or a cooked .eok played (3D
-- slice 5). --shot FILE renders the model under fixed
-- settings and exits.
module "viewer3" {
  output        = "exe",
  platforms     = { "host" },
  publish       = true, -- on the path through kormake link tools
  engine_module = true,
  deps          = { "core", "platform", "platform_hid", "math", "render", "render3", "scene", "scene3", "mesh3",
                    "camera3", "debug3", "light3", "model3", "anim3", "particle3", "mok", "asset", "krome", "frameloop" },
}
