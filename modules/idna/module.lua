-- A host name as people write it, to the name DNS has: UTS 46 and Punycode, the engine's own
-- so a name means one host on every OS. The rules, and no Unicode table: a program that
-- wants names beyond ASCII names idna_small or idna_full beside it (net slice 1, N11).
module "idna" {
  deps = { "core" },
  test_files = { "modules/idna_full/data/IdnaTestV2.txt" }, -- Punycode there and back over every label of Unicode's test file
}
