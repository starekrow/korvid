-- MikkTSpace (vendor/, unchanged; zlib, its header): tangents where a normal-mapped mesh has
-- none, as Blender and glTF expect them, for the model cook (goldberg's gltf converter). Its
-- acos and cos go through kv's math (src/), so its tangents are the same on every platform.
module "mikktspace" {
  deps = { "core", "math" },
}
