# Tasks

What you might want to do, in your words, with the page that answers it and the names to
look up there. Missing something? It may not be built yet, or this list may be behind:
the [module catalog](README.md#modules) has everything.

## Getting going

- **Build the engine and run an example:** [the project README](../README.md#quick-start), then [kormake](../tools/kormake/README.md)
- **Learn the engine by building a small game:** [An introduction to Korvid](guides/introduction.md)
- **Start a new game:** [An introduction to Korvid](guides/introduction.md#1-a-module), `FrameLoopConfig`, `frameloop_main`
- **Keep my game in its own repository:** [Modules](concepts/modules.md#the-files), `korvid.config`
- **Write a module:** [Modules](concepts/modules.md#writing-one), `ModuleDesc`, `KV_MODULE_DEFINE`
- **Write a command-line tool on the engine:** [tool](../modules/tool/README.md), `tool_main`, `tool_finish`
- **Wait on a socket or a child process without polling:** [tool](../modules/tool/README.md#a-tool-that-waits), `platform_watch_add`
- **Run a command and read its output:** [platform](../modules/platform/README.md), `Process::spawn`, `Process::shell`
- **Write a tool top to bottom, with blocking calls, and keep the engine running:** [tool](../modules/tool/README.md#straight-line-work), `tool_task`, `NetListener::accept(seconds)`, `NetSocket::read(buf, cap, seconds)`, `NetSocket::write_now`, `net_connect_now`, `Process::wait`
- **Connect to another machine, over IPv4 or IPv6, with a timeout:** [platform](../modules/platform/README.md), `net_addr_parse`, `net_connect_now`
- **Send and receive UDP datagrams, for my own netcode:** [platform](../modules/platform/README.md), `NetDatagram`, `kNetDatagramSafe`
- **Find other copies of my game on the local network:** [platform](../modules/platform/README.md), `NetDatagram::join`, `NetDatagram::set_multicast`, `NetDatagram::set_broadcast`, `net_interfaces`
- **Take a host name a player typed, in any script:** [idna](../modules/idna/README.md) with [idna_full](../modules/idna_full/README.md) in the deps, `idna_from_utf8`, then `net_lookup_now`
- **Take host names with accents or in Chinese, Japanese or Korean, without the full Unicode tables:** [idna_small](../modules/idna_small/README.md) in the deps
- **Show a player the name behind an `xn--` host:** [idna](../modules/idna/README.md), `idna_to_utf8`
- **Find a host's addresses by name, with a timeout:** [platform](../modules/platform/README.md), `net_lookup_now`, `NetAddrs`
- **Look up a host's addresses without the frame waiting:** [net](../modules/net/README.md#using-it), `net_lookup`, `net_lookup_result`
- **Connect to a host by name without the frame waiting, and talk over it:** [net](../modules/net/README.md#using-it), `net_connect`, `IoQueue::read`, `IoQueue::write`
- **Connect securely (TLS) without the frame waiting:** [net_tls](../modules/net_tls/README.md) (Linux, Windows, Android, macOS and iOS), `NetTls`, `NetConnectRequest::tls`
- **Listen for secure (TLS) connections:** [net_tls](../modules/net_tls/README.md), `NetListenRequest::tls`, `NetIdentity`
- **Fetch a URL, or post to one, without the frame waiting:** [http](../modules/http/README.md#using-it), `http_get`, `http_post`, `http_request`, `http_result`, `http_failure`
- **Fetch a URL from a tool, waiting:** [http](../modules/http/README.md#using-it), `http_get_now`, `http_request_now`, `http_bytes_result`
- **Download a file so it lands whole, checked against its hash:** [http](../modules/http/README.md#using-it), `http_download`, `HttpSink::file`, `HttpRequest::sha256`, `http_download_now`
- **Resume a download that was cut:** [http](../modules/http/README.md#how-it-works), `HttpSink::file`, `HttpResponse::resumed`, `http_download`
- **Open a WebSocket's connection, or a tunnel through `CONNECT`:** [http](../modules/http/README.md#how-it-works), `HttpRequest::upgrade`, `IoCompletion::made`
- **Hand one of your streams to another thread for a while, as a splice does:** [platform](../modules/platform/README.md#quick-reference), `io_stream_lend`, `io_stream_lend_end`
- **Stream a response as it comes, or upload in pieces:** [http](../modules/http/README.md#using-it), `HttpSink::chunks`, `http_read`, `HttpBody::pieces`, `http_send`, `http_head`, `http_progress`
- **Upload a file, or a stream's bytes, over HTTP:** [http](../modules/http/README.md#how-it-works), `HttpBody::file`, `HttpBody::conn`, `HttpRequest::expect`
- **Reuse connections to a host, or close them when the network changes:** [http](../modules/http/README.md#how-it-works), `HttpRequest::reuse`, `HttpConfig::per_host`, `http_pool_close`
- **Follow redirects, or say which may be followed:** [http](../modules/http/README.md#how-it-works), `HttpRequest::redirects`, `kHttpAllowDowngrade`, `kHttpAllowPrivate`, `kHttpAnyHost`
- **Keep a connect off loopback and private addresses:** [net](../modules/net/README.md#how-it-works), `NetConnectRequest::deny`, `kNetDenyLocal`, `net_addr_classes`
- **Read a URL someone typed, encode a query, or resolve a redirect's `Location`:** [http](../modules/http/README.md#using-it), `http_url_parse`, `http_url_query`, `http_url_resolve`
- **Run my module's network work on the net thread:** [net](../modules/net/README.md#how-it-works), `NetGuest`, `net_guest_add`, `net_guest_connect`
- **Decompress a gzip or deflate stream of unknown length in bounded memory:** [inflate](../modules/inflate/README.md#streaming-through-a-window), `InflateWindow`, `inflate_window`
- **Connect to a host by name from a tool, waiting:** [net](../modules/net/README.md#using-it), `net_connect_now`, `NetStream`
- **See what the network is doing in a running program:** [net](../modules/net/README.md#how-it-works), `ls /net/conns`, `print /net/stats` in the CLI
- **Give another module's work to the I/O queue, with a thread of its own:** [platform](../modules/platform/README.md#how-it-works), `IoProvider`, `io_provider_add`, `io_stream_make`
- **List this machine's network addresses:** [platform](../modules/platform/README.md), `net_interfaces`, `NetInterface`
- **Listen on IPv4 and IPv6 at once:** [platform](../modules/platform/README.md), `NetListener::open`, `NetScope::Any`, `NetListener::families`
- **Read an IP address someone typed, or print one:** [platform](../modules/platform/README.md), `net_addr_parse`, `net_addr_format`, `NetAddr`
- **Know when a child process exits, without polling:** [platform](../modules/platform/README.md), `platform_watch_add`, `PlatformWatch::add(Process)`
- **Add a command-line flag to my game:** [frameloop](../modules/frameloop/README.md#using-it), `FrameLoopConfig::flags`, `frameloop_flag`, `frameloop_option`

## When code runs

- **Run code every tick:** [Frame loops and scheduling](guides/frame-loop-and-scheduling.md#placing-a-system), `SystemDesc`
- **Make one system run after another:** [Scheduling](concepts/scheduling.md#how-the-order-is-solved), `.after`, `.before`
- **Read a value before another system changes it this phase:** [Scheduling](concepts/scheduling.md#early-reads-order-or-snapshot), `^` in `reads`
- **Understand an init error about writers, cycles or torn reads:** [Frame loops and scheduling](guides/frame-loop-and-scheduling.md#when-init-refuses)
- **See the order the engine chose, and why:** [Scheduling](concepts/scheduling.md#reading-the-schedule), the `order` lines at startup
- **Run code once per frame drawn, for presentation:** [Cycles](concepts/cycles.md#the-frame-cycle-once-per-frame-drawn), `Phase::Frame`
- **Do background work in spare time:** [Cycles](concepts/cycles.md#the-work-cycle-while-there-is-work), `Phase::Work`, `ctx.more()`, `ctx.time_left()`
- **Do something N ticks from now:** [Modules](concepts/modules.md#timers-and-triggers), `ctx.schedule_in`, `ctx.cancel`
- **React when a value crosses a threshold:** [Modules](concepts/modules.md#timers-and-triggers), `TriggerDesc`, `StateEdge`
- **Pause the game, step it, or run it in slow motion:** [Cycles](concepts/cycles.md#the-sim-cycle-ticks), `engine_pause`, `engine_step`, `engine_time_scale`
- **Keep a system running while paused:** [Modules](concepts/modules.md#pause), `RunWhen::Always`
- **Hold the sim while something loads:** [Cycles](concepts/cycles.md#the-sim-cycle-ticks), `engine_hold`, `HoldLoading`
- **Spread a loop over every core:** [Modules](concepts/modules.md#systems), `parallel_for`, `parallel_reduce`
- **Quit, or react to the window closing:** [frameloop](../modules/frameloop/README.md#using-it), `ExitRequested`, `engine_request_quit`

## Entities and data

- **Define a component:** [Modules](concepts/modules.md#components), `KV_FIELDS`, `KV_COMPONENT`
- **Define a ktable:** [Modules](concepts/modules.md#ktables), `KTableDesc`
- **Spawn and destroy entities:** [Modules](concepts/modules.md#how-code-flows-through-a-tick), `ctx.spawn_later`, `ctx.destroy`, `ctx.write_ktable`
- **Give one entity data the rest of its ktable doesn't have:** [core](../modules/core/README.md#how-it-works), `ctx.attach`, `ctx.prop_set_int`
- **Name an entity and find it again:** [core](../modules/core/README.md#how-it-works), `ctx.name_later`, `engine_entity_find`
- **Send a message from one module to another:** [Modules](concepts/modules.md#events), `ctx.emit`, `HandlerDesc`
- **Share a module's data with other modules:** [Modules](concepts/modules.md#startup-shutdown-the-record), `engine_publish`, `ctx.resource<T>`
- **Allocate memory in a module:** [Modules](concepts/modules.md#memory-in-a-module), `self.arena`, `self.general`, `MemScope`
- **Start a fresh run without restarting the process:** [core](../modules/core/README.md#quick-reference), `engine_sim_reset`, `SimReset`

## Things on screen

- **Draw a sprite:** [sprite](../modules/sprite/README.md), `Transform2`, `Sprite`
- **Move, zoom or follow with the camera:** [sprite](../modules/sprite/README.md#quick-reference), `Camera2`, the resource `sprite.camera`
- **Make one thing follow another:** [scene](../modules/scene/README.md), `Parent`, `Local2`
- **Put text on screen:** [text](../modules/sprite_text/README.md), `Text`, `sptext_set`
- **Animate a sprite: flipbook, fade, motion:** [anim](../modules/anim/README.md), `anim_load`, `AnimPlayer`
- **Draw a Tiled map:** [tilemap](../modules/tilemap/README.md), `tilemap_load`, `tilemap_spawn`
- **Build a menu, a HUD or a dialogue box:** [ui](../modules/sprite_ui/README.md), `spui_load`, `spui_open`
- **Build a tool's interface:** [krome](../modules/krome/README.md)
- **Draw a skin cut from sheets, with pixel fonts and frames:** [krome](../modules/krome/README.md#how-it-works), `region`, `fit`, `frames`, `font=".kbf"`, `pixel`, `gain`
- **Place a skin's pieces, move them, and take presses by their shape:** [krome](../modules/krome/README.md#how-it-works), `l`/`t`/`r`/`b`, `x`/`y`, `transition`, `after`/`every`, `marquee`, `mask`, `mask-alpha`, `dial`
- **Write a custom shader for a material:** [render](../modules/render/README.md)
- **Take a screenshot from the command line:** [frameloop](../modules/frameloop/README.md#using-it), `--screenshot`

## 3D

- **Draw meshes made in code:** [mesh3](../modules/mesh3/README.md), `Mesh3`, `shape3_box`, `renderer3_mesh_create`; [render3](../modules/render3/README.md), `Material3Desc`
- **Place things in 3D and parent them:** [scene3](../modules/scene3/README.md), `Transform3`, `Local3`, `Parent`; [math](../modules/math/README.md#3d), `Placement3`, `quat`
- **Follow the player with a 3D camera, or fly one:** [camera3](../modules/camera3/README.md), `Camera3`, `camera3_orbit`, F8
- **Draw debug shapes in 3D:** [debug3](../modules/debug3/README.md), `debug3_box`, `debug3_axes`
- **Detect when two things touch in 3D:** [collision3](../modules/collision3/README.md), `Collider3`, `Overlap3Begin`, `Overlap3End`
- **Find what a ray or a moving shape would hit in 3D:** [collision3](../modules/collision3/README.md#quick-reference), `collision3_ray`, `collision3_cast`, `collision3_overlap`
- **Give a model colliders in Blender:** [goldberg](../tools/goldberg/README.md#converters), a `*_col` node, the `collider`, `layer` and `surface` properties; [viewer3](../tools/viewer3/README.md) draws them
- **Put walls and floors that never move in the way:** [collision3](../modules/collision3/README.md#using-it), `collision3_static_add`; [lok](../modules/lok/README.md), `Static3Writer`
- **Find what is under the mouse in a 3D world:** [camera3](../modules/camera3/README.md), `camera3.pointer`, `camera3_ray`; [collision3](../modules/collision3/README.md#using-it), `collision3_ray`
- **Test two shapes against each other without the engine:** [math](../modules/math/README.md#quick-reference), `convex3`, `convex3_distance`, `convex3_cast`, `ray3_convex`
- **Put sprites under or over the 3D world:** [render3](../modules/render3/README.md), `View3::layer`
- **Make smoke, sparks or fire in 3D:** [particle3](../modules/particle3/README.md), `Emitter3Desc`, `Effect3`, `particle3_play`
- **Put a scorch mark, a stain or a blob shadow on the 3D world:** [decal3](../modules/decal3/README.md), `Decal3`, `decal3_spawn`, `BlobShadow3`; [mesh3](../modules/mesh3/README.md), `NoDecals3`
- **Stand a sprite in the 3D world (a tree, a character, an icon):** [billboard3](../modules/billboard3/README.md), `Billboard3`, `Billboard3Facing`
- **Draw glass or anything see-through in 3D:** [render3](../modules/render3/README.md#behaviour-worth-knowing), `AlphaMode3::Blend`; [mesh3](../modules/mesh3/README.md), `SortBias3`
- **Split the screen, or draw a minimap or a second view:** [camera3](../modules/camera3/README.md), `Cameras3`, `Camera3::rect`; [render3](../modules/render3/README.md), `renderer3_views`
- **Load a model made in Blender or saved as glTF:** [model3](../modules/model3/README.md), `model3_load`, `model3_spawn`; [goldberg](../tools/goldberg/README.md), `.blend`, `.gltf`, `.glb` cooked to `.mok`
- **Light a scene: ambient, sun, point lights, fog, a sky:** [render3](../modules/render3/README.md#using-it), `View3::env`, `Environment3`; [light3](../modules/light3/README.md), `Light3`, `light3_of`
- **Give a mesh a lit material with texture maps:** [render3](../modules/render3/README.md), `Material3Desc`, `TextureMap3`
- **Smooth the world's edges:** [render3](../modules/render3/README.md#how-it-works), `View3::samples`, `Camera3::samples`
- **Look at a model live as it is saved:** [viewer3](../tools/viewer3/README.md)
- **See normals, roughness, the lights chosen, mip levels:** [render3](../modules/render3/README.md#how-it-works), `Debug3View`; [camera3](../modules/camera3/README.md), F7
- **Bring an effect made in Effekseer into a game:** [goldberg](../tools/goldberg/README.md#converters), the `efk` converter, `.efkefc` cooked to `.eok`; [particle3](../modules/particle3/README.md), `particle3_effect_load`; [viewer3](../tools/viewer3/README.md) to play it as it is saved
- **Turn effects off, or sort every emitter one way (a quality setting):** [particle3](../modules/particle3/README.md), `particle3_enable`, `particle3_sort_override`; [decal3](../modules/decal3/README.md), `decal3_enable`; warren's `--no-fx` and `--particle-sort`
- **Move a body in 3D and have walls stop it:** [collision3](../modules/collision3/README.md#how-it-works), `Move3`, `MoveResult3`
- **Walk a character up stairs and ramps:** [collision3](../modules/collision3/README.md#using-it), `Character3`, `character3_of`
- **Make a lift or a moving platform:** [collision3](../modules/collision3/README.md#using-it), `Collider3Carrier`
- **Lay out a 3D level in Tiled from pieces made in Blender:** [warren](../examples/warren/README.md#from-blender-and-tiled-to-the-game); [goldberg](../tools/goldberg/README.md#converters), the type `level3.map`; [viewer3](../tools/viewer3/README.md), `--tileset`
- **Save a whole level from Blender as one scene:** [goldberg](../tools/goldberg/README.md#converters), the type `level3.scene`, a node's `class`
- **Load a 3D level and build it:** [level3](../modules/level3/README.md#using-it), `level3_load`, `level3_spawn`, `level3_entities`
- **See a saved map in the running game:** [level3](../modules/level3/README.md#how-it-works), `goldberg watch`, `LevelBuild::entry == "reload"`
- **Find a way round the walls in 3D:** [nav3](../modules/nav3/README.md#using-it), `nav3_load`, `nav3_path`, `nav3_follow`
- **Walk to where the player clicked:** [nav3](../modules/nav3/README.md#using-it); [camera3](../modules/camera3/README.md), `camera3.pointer`; [collision3](../modules/collision3/README.md), `collision3_ray`; an action bound to `mouse left`
- **Play a sound at a place in the world, or on an entity:** [audio3](../modules/audio3/README.md#using-it), `audio3_play`, the `audio3.listener` resource
- **Play a model's clips, crossfade them, and read where a joint is:** [anim3](../modules/anim3/README.md), `Animator3`, `anim3_play`, `Pose3`
- **Hang a sword in a character's hand:** [anim3](../modules/anim3/README.md), `Socket3`, `socket3_of`
- **Bring a Mixamo character and its clips into a game:** `tools/mixamo-import.py` (run in Blender), then [goldberg](../tools/goldberg/README.md#converters)'s `.blend` or a committed `.glb`; warren's `assets/hero/make_hero.sh`
- **Look at a model's clips and its skeleton:** [viewer3](../tools/viewer3/README.md), N, C, B, Space and the arrows; the panel's Skeleton
- **Find the row of a model's node by name:** [model3](../modules/model3/README.md), `model3_spawn`'s `nodes`, `model3_node`
- **Draw a skinned character, posed by its clips:** [anim3](../modules/anim3/README.md#how-it-works), an `Animator3` on the row `Skin3` names; [model3](../modules/model3/README.md), `model3_spawn`; [warren](../examples/warren/README.md) for a character with a sword, idling, walking, running and swinging
- **See all of it in one program:** [orbit](../examples/orbit/README.md)

## Movement and collision

- **Detect when two things touch:** [collision](../modules/collision/README.md), `Collider2`, `OverlapBegin`, `OverlapEnd`
- **Move a body and have walls stop it:** [collision](../modules/collision/README.md#how-it-works), `Move2`, `MoveResult2`
- **Collide with a tile map:** [collision](../modules/collision/README.md#how-it-works), `tilemap_collide`
- **Find what is in an area, or what a shot would hit:** [collision](../modules/collision/README.md#quick-reference), `collision_query`, `collision_cast`, `collision_cast_all`

## Input and sound

- **Read controls as actions, not keys:** [platform_hid](../modules/platform_hid/README.md), `input_actions`, `action_pressed`, `action_axis`
- **Show an on-screen gamepad on a phone:** [frameloop](../modules/frameloop/README.md#quick-reference), `FrameLoopConfig::touchpad_layout`
- **Play a sound or music:** [audio](../modules/audio/README.md), `audio_play`

## Assets, levels and saves

- **Load a texture or a material:** [asset](../modules/asset/README.md), `asset_load_texture`, `asset_load_material`, `AssetReady`
- **Load and unload a group of assets together:** [asset](../modules/asset/README.md#lifetimes)
- **Ship assets in a pack:** [kpack](../tools/kpack/README.md)
- **Cook assets from sources:** [goldberg](../tools/goldberg/README.md)
- **Go from one level to another:** [level](../modules/level/README.md), `level_request`, `LevelBuild`
- **Save and load a game:** [save](../modules/save/README.md), `save_ktables`, `save_fields`

## Debugging and measuring

- **Talk to a running game from a terminal:** [frameloop](../modules/frameloop/README.md#using-it), `--cli-stdin`, `--cli-port`
- **Find where two runs stop matching:** [Frame loops and scheduling](guides/frame-loop-and-scheduling.md#same-input-same-game), `--hash`, `--hash-systems`
- **Record a run and replay it exactly:** [frameloop](../modules/frameloop/README.md#using-it), `--record`, `--replay`
- **Profile a frame:** [frameloop](../modules/frameloop/README.md#using-it), `--profile`, `--prof-report`, `KV_ZONE`
- **Catch a long frame:** [frameloop](../modules/frameloop/README.md#using-it), `--hitch-ms`
- **Measure what a wake costs (threads, wakeups, a CLI line's round trip and syscalls):** [Threads and events](design/thread-event-refactor.md#measured-one-socket-event), `tools/wake-numbers.sh`
- **See where memory went, or cap a module's:** [core](../modules/core/README.md#how-it-works), `mem_report`, `HeapDesc`
- **Write tests for a module:** [core](../modules/core/README.md#quick-reference), `KV_CHECK`, `kormake test`

## Scripting

- **Script a tool in Lua:** [kvscript](../tools/kvscript/README.md), [script](../modules/script/README.md)
- **Embed Lua in a module:** [lua](../modules/lua/README.md)

## Not built yet

- **Shadow maps:** planned in [the 3D roadmap](PRDs/3D-Roadmap.md) (blob shadows stand in: [decal3](../modules/decal3/README.md), `BlobShadow3`); physics and more animation types are on the roadmap in [the project README](../README.md)
