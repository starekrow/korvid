-- krome_dir: a Krome skin opened from a directory the program was handed (Krome slice 9, KR38).
-- The directory is mounted held at a place of its own, its .kim files compiled in process and
-- checked, every path they write held inside it, and saved files taken again. A module of its
-- own so a program that opens only cooked screens does not link the compiler.
module "krome_dir" {
  deps          = { "core", "platform", "asset", "kim", "kimb", "krome" },
  test_deps     = { "platform_hid" },
  engine_module = true,
}
