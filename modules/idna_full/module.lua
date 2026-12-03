-- The Unicode tables for every host name, as UTS 46 has it: the mapping, NFC, and the classes
-- the bidi and joiner rules read (net slice 1, N10, N11). A program names this beside idna
-- when its names may be anything a person can type. Made by data/idna.lua from the Unicode
-- files beside it.
module "idna_full" {
  deps          = { "core", "idna" },
  engine_module = true,
  test_deps     = { "idna_small" }, -- the file again with both linked: the full ones win
  test_files    = { "modules/idna_full/data/IdnaTestV2.txt", "modules/idna_full/data/NormalizationTest.txt" },
}
