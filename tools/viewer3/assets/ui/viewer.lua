-- The viewer's panel: what it starts with. The viewer (src/viewer.cc) sends the model's
-- statistics, nodes and materials, and reads the settings back each tick.
return {
  model = {
    title = "", status = "", stats1 = "", stats2 = "", stats3 = "", tab = "nodes",
    debug = "shaded", tonemap = "neutral", exposure = 1, msaa = true, grid = true, colliders = true, skeleton = false, clip = "",
    ambient = 0.5, sun = true, sun_lux = 3, sun_turn = 40, points = 0, point_cd = 8, spin = false,
    fog = false, fog_density = 0.02, sky = true,
    nodes = {}, materials = {},
  },
}
