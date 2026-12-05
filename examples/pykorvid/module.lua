-- korvid for Python: one file, korvid.py, staged beside the game's library. Nothing is
-- compiled and nothing in it names an engine function: it reads the library's own tables
-- (kv_abi_list, korvid_abi/core/kv_api.h) and makes the bindings from them when it is
-- imported. A game depends on it and is a shared library itself (examples/hello_python).
-- An example and an exploration (docs/design/c-abi.md), not part of the engine.
module "pykorvid" {
  output  = "headers",
  runtime = { "src/korvid.py" },
}
