-- meshoptimizer 0.22 (vendor/, unchanged; MIT, vendor/LICENSE.md): the vertex cache, overdraw
-- and fetch orders and the quantization the model cook uses (goldberg's gltf converter). Only
-- the parts the cook calls are compiled (src/meshopt.cc). Its float math is sqrtf and fabsf,
-- exact everywhere, so its orders are the same on every platform.
module "meshopt" {
  deps = { "core" },
}
