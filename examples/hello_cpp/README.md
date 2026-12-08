# hello_cpp

[hello](../hello/README.md) again, by someone who reaches for the standard library first.
The game is the same (one sprite; the arrow keys steer it, Space pulses it) and so is the
engine API it is written against. Only the dialect differs. Just for fun: the engine's own
code uses none of this.

```bash
kormake hello_cpp
```

```bash
build/linux-debug/bin/hello_cpp
```

## What is different from hello

| hello | hello_cpp |
|---|---|
| `for (u32 i = 0; i < k.rows(); ++i) if (!k.alive(i)) continue;` | `for (const auto row : alive(blobs))`, an `iota` filtered by liveness |
| `kPulseTicks = 20` | `ticks`, a `std::chrono::duration` of 1/60 s, which the log prints as `333ms` |
| `KV_INFO("...%llu", (unsigned long long)ctx.tick)` | `say("tick {}: key {}", ctx.tick, down.key)`: `std::format_to_n` into a stack buffer, with `std::formatter`s for `kv::Key` and `kv::ExitReason` |
| two handlers that each set a sprite's look | one `dress()` constrained by a `BlobEvent` concept |
| a global-scope material and a row nobody destroys | `Owned<release>`, a move-only handle owner: `AssetScope` and `Blob` |
| no module state | a `Game` of those two owners, constructed in the module's arena at startup and destroyed in `shutdown` |
| a ternary clamp | `std::clamp` |

## The owners

`Owned<release>` holds an engine and a `kv::Handle` and calls `release` once, in its
destructor. `AssetScope` releases an asset scope (and with it the ball's material and
texture); `Blob` destroys the blob's row. In `startup` they are locals, so every early
return gives back what was made so far. On success they move into the `Game`, which
`shutdown` destroys: the blob first, then the scope, by member order.

## What stayed as the engine has it

- The tables (`k_systems`, `k_handlers`, ...) are C arrays and `KV_ON`, `KV_FIELDS` and
  `KV_EVENT_EX` are macros: `kv::Span` is made from an array, and the macros take the
  event's name from its spelling.
- The module record is `kv::hello_cpp_module`, in `include/korvid/hello_cpp/module.h`,
  where kormake's generated module list looks for it.
- The toolchain's flags: C++20, `-fno-exceptions`, `-fno-rtti`. So no `std::expected` or
  `std::print`, failures are `return false`, and a `std::format` error would abort
  rather than throw. A pending `Calm` timer is not owned either: cancelling one needs a
  `TickContext`, which a destructor does not have.
- Linux only so far: it is not in `kormake.lua`'s Windows or macOS lists.

The ball is testbed's, from **Shiny boulders** by SpiderDave, CC0 1.0
([assets/CREDITS.md](assets/CREDITS.md)).
