-- The small Unicode table for host names: the code points a label can hold with nothing more
-- than core's case folding (Latin, Greek, Cyrillic, Chinese, Japanese, Korean). What it
-- converts is exactly what idna_full would; the rest it refuses by name (net slice 1, N11).
-- Made by modules/idna_full/data/idna.lua.
module "idna_small" {
  deps          = { "core", "idna" },
  engine_module = true,
  test_deps     = { "idna_full" }, -- the tests hold each answer to the full tables'
  test_files    = { "modules/idna_full/data/IdnaTestV2.txt" },
}
