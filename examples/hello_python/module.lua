-- hello, in Python: the game the introduction builds (examples/hello), as one .py over
-- examples/pykorvid. What kormake builds is the engine this game uses, as a library
-- Python loads (pic/bin/libhello_python.so), with hello_python.py and korvid.py staged
-- beside it and the assets cooked as for any program:
--
--   kormake build linux-debug hello_python
--   python3 build/linux-debug/pic/bin/hello_python.py
module "hello_python" {
  output   = "shared",
  deps     = { "core", "math", "platform_hid", "asset", "asset_render", "sprite", "frameloop", "pykorvid" },
  runtime  = { "src/hello_python.py" },
  licenses = { "assets/CREDITS.md", "assets/LICENSE-CC0.txt" },
}
