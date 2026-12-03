-- The engine's cooked 3D formats, as plain functions over bytes (3D slice 2): the model
-- format, .mok, and the texture format, .ktex (RGBA8 with its mip levels). goldberg writes them
-- (its gltf and ktex converters); model3 and asset_render read them. Shared as kim and kimb are:
-- no engine state, no I/O.
module "mok" {
  deps = { "core", "math" },
}
