-- hello, in the C++ its author would rather be writing: the game the introduction builds
-- (examples/hello), against the same C++ API, with the standard library let in. Ranges,
-- concepts, <format>, <chrono>; no macros it could avoid. Built with the toolchain's own
-- flags, so still C++20 with no exceptions and no RTTI (README.md has what that costs).
module "hello_cpp" {
  output        = "exe",
  engine_module = true,
  deps          = { "core", "math", "platform_hid", "asset", "asset_render", "sprite", "frameloop" },
  licenses      = { "assets/CREDITS.md", "assets/LICENSE-CC0.txt" },
}
