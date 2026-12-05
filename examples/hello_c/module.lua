-- hello, in C: the game the introduction builds (examples/hello), written against the C
-- ABI alone (docs/design/c-abi.md). Not an engine module: its record is built at run time
-- (kv_module_build) and handed to the frame loop, after the modules it links.
module "hello_c" {
  output   = "exe",
  language = "toolchain.hello_c", -- its C: warnings on, and errors (examples/toolchain-hello_c)
  deps     = { "core", "math", "platform_hid", "asset", "asset_render", "sprite", "frameloop" },
  licenses = { "assets/CREDITS.md", "assets/LICENSE-CC0.txt" },
}
