-- The C that hello_c is written in: what a module of a game's own C is compiled with,
-- where the platform toolchains' C flags are for vendored libraries and silence every
-- warning. A module names it (`language = "toolchain.hello_c"`) and its src/*.c is built
-- with the toolchain's cflags less `without`, plus `cflags`: ISO C11, the warnings on,
-- and warnings errors, as the engine's C++ is held. Nothing to compile here: a language
-- module is its table. docs/design/c-abi.md has where this is going (other languages'
-- build steps).
module "toolchain.hello_c" {
  output   = "headers",
  language = {
    sources = "c",
    without = { "-w", "-std=gnu11" },
    cflags  = { "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Werror" },
    platforms = {
      windows = { without = { "/W0" }, cflags = { "/std:c11", "/W4", "/WX" } },
    },
  },
}
