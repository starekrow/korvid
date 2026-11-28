# Paths: one namespace, read where they are written

Nov 27, 2026 · @starekrow · draft, reviewed (see Decided)

What a path means in Korvid, everywhere: where it is rooted, how one written in a file is
read, which strings are paths at all, and how the asset system's files and the CLI's
filesystem become one tree. Nothing here is built. It is written before any code because it
changes what a string means in every format the engine reads.

**Principles:** [10. Say it once](../principles.md#10-say-it-once): one rule for a path,
in one function, where there are five now;
[5. Fail loudly, with names](../principles.md#5-fail-loudly-with-names): a path that leaves
its root, or names nothing, says so with the file and line that wrote it;
[3. Your declarations are a contract](../principles.md#3-your-declarations-are-a-contract):
which strings are paths is declared by a format's schema, never guessed. No principle is
traded off. `principles.md` is unchanged by this record.

## Why now

Krome slice 9's milestone 5 (KR38, a skin opened from a directory) stopped on it. A converted
skin names its own pictures, fonts, masks and scripts. Krome reads every such string from
the asset root, so a skin in a directory of its own cannot name its files without knowing
where it will be mounted, and two skins cannot be open at once unless each is written for a
different place. Rewriting the strings after the fact would mean guessing which are paths:
the markup's schema does not say.

Looking at that showed it is not Krome's alone. The engine has five meanings for a path and
no rule for which a string has.

## What there is now

Surveyed Nov 27 on `krome-slice-9` (90b014d).

| kind | where | rules |
|---|---|---|
| OS path | `platform` (`io_read_file`, `io_list_dir`, `io_stat`) | UTF-8, `/` on every OS; no length limit of the queue's own (Windows gets `\\?\` past `MAX_PATH`). Relative ones are the process's working directory's |
| Logical asset path | `IoQueue::read_asset`, `pack_normalize` (`modules/pack`) | `/` or `\` as separators, repeats folded, `.` dropped; `..`, a leading `/` and an empty result refused (EINVAL); at most 255 bytes; case-sensitive in a pack, the filesystem's in a directory. Looked for in the mounts, the newest first |
| An asset's identity | `asset_load_*` (asset, asset_render) | the string as given, interned, not normalized, at most 127 bytes: `a//b.png` and `a/b.png` are two assets of one file |
| A name that is a path | Krome's `use "krome/std"` | `krome/std.kimb` in the asset tree. `kimc` and goldberg read the first segment as a root's name (`--root NAME=DIR`) |
| CLI path | `cli_resolve` (core `cli.h`) | `/`-rooted, against the session's `cd`; `.` and `..` (clamped at `/`); `@name` is a ktable's row. Its mounts (`/ktables`, `/krome`, `/dev`, `/textures`, ...) are live objects listed and described, never bytes |

The asset tree is already laid out by module: kormake cooks each module's `assets/` to
`<tree>/<module>/` (`build/assets/<program>/<module>/...`), so a logical path's first segment
is the module that owns the file (`krome/std.kimb`, `kromedemo/skin.png`). Nothing says so as
a rule.

How each format that names another file reads the name:

| format | names | read |
|---|---|---|
| Tiled `.tmj`, `.tsj` (tilemap) | a tileset's `source`, an `image` | **relative to the file that names it**, `..` allowed, above the root an error (`tilemap_resolve`) |
| `.kbf` (asset) | its `image` | **beside the `.kbf`**: its directory prepended, not normalized, so `../` is refused later by `read_asset` |
| material JSON (asset_render) | `texture` | from the root |
| `.sheet.json` (anim) | `texture` | from the root |
| sprite_ui documents | `texture`, sounds, `font` | from the root |
| `.kim` / `.kimb` (krome) | `use`, `script`, `image`, `font=`, `mask=` | from the root; `use` is a name plus `.kimb` |
| Krome's Lua | `kim(file, screen)`, an image set from the model | from the root |
| `LevelDesc::map` (level) | the map | from the root |
| goldberg's `.berg` | patterns, `shell`, `exec`, `out` | relative to the `.berg` file; `out` under the module |

So the two formats that came from elsewhere (Tiled's, and the bitmap font's) read a path
where it is written, and the engine's own read it from the root. Each does it in code of its
own.

Smaller things found on the way, each worth fixing whatever is decided here:

- An asset's identity is not normalized (above).
- `texture.h` and `material.h` still say a texture is read from `<exe dir>/assets/<path>`;
  `PlatformMounts`' comment says the same of the mounts' order; kpack's README says files are
  staged under `bin/assets/`. Each predates goldberg's trees.
- `.kbf`'s join is a concatenation, so a `..` in it fails as an invalid path rather than as
  one outside the root.

## The proposal

### One namespace

Every path the engine reads as a name for something (an asset, a live object, a program's own
file) is in one tree rooted at `/`. Its top is mounts:

| mount | what | from |
|---|---|---|
| `/assets` | the asset system as files: what `read_asset` finds today, its mounts in their order | platform |
| `/assets/<module>/` | a module's cooked assets, as now | kormake's trees and packs |
| `/user/settings`, `/user/data`, `/user/cache` | the program's own directories (`platform_user_dir`), where a program mounts them | platform, when asked |
| anything else a program mounts | a directory it wants its documents to reach: a music library's roots at `/media/<root>` | the program (Decided, 2) |
| `/ktables`, `/krome`, `/dev`, `/textures`, ... | the CLI's object views, as now | each module's `CliMountDesc` |

An OS path is not in it. It enters the tree only by being mounted (`mount_dir_at(dir,
"/assets/skins/blue")`), which is also what keeps what a document can reach to what the
program gave it (below). Tools' command lines keep OS paths, read from the working directory,
as every command line does.

### Read where it is written

A path in the tree is written with `/` separators, UTF-8; a `\` is read as one too (Decided, 7).

- **Absolute** when it starts with `/`: from the root (`/assets/krome/std.kimb`).
- **Relative** otherwise, against a **base**: the directory of the file it is written in.
  `.` and `..` are segments: written in `/assets/mygame/form.kim`, at the top of the mygame
  module's assets, `../stylepacks/brown.kimb` is `/assets/stylepacks/brown.kimb`, the
  stylepacks module's; written in `/assets/mygame/ui/form.kim` it takes `../../`.
- **Above the root is an error** in a file, with the file, its line and the path, as Tiled's
  maps already are. The CLI's `cd ..` at `/` stays at `/`, as a shell's does: a session is
  not a file.
- **One function** resolves every one (`path_resolve(base, text, out)`, in core beside
  `cli_resolve`, which becomes a use of it): folds repeated `/`, drops `.`, applies `..`,
  refuses an empty segment list past the root, a NUL, and a segment that is not valid UTF-8.
  Its output grows to the path (Decided, 4).
- **An asset's identity is its resolved, absolute path, without regard to case** (Decided, 3).
  `a//b.png`, `./a/b.png`, `x/../a/b.png` and `A/B.PNG` written in the right places are one
  asset, loaded once.

The base where there is no file:

| who | base |
|---|---|
| a file (markup, JSON, a map, a `.berg`) | its own directory |
| a Lua script | its own file's directory; a screen's script's paths are its screen's |
| C++ (`asset_load_texture(e, "rocks/rock.png")`) | `/assets`, so every call written today means what it does now |
| a model value bound to a path (`image=@cover`) | `/assets`, as C++'s: the program put it there, and mounted what it names (Decided, 2) |
| the CLI | the session's directory |

### Which strings are paths

A string is a path because its format's schema says so, and it is resolved when the file is
read or compiled, never when it is used:

- **kimb** gains `KimbType::Path`. `image` (the node's content and the property), `font=`
  (unless it names an inline font), `mask=` and `script` are paths. `use` is a module's name,
  not a path (Decided, 1): `use "krome/std"` is `/assets/krome/std.kimb` from any file. `kim_compile`
  resolves each against the document's own path and writes the absolute path into the
  `.kimb`, so the runtime never resolves one and a cooked screen reads as it did.
- **The JSON formats** name their path fields where they are parsed (material `texture`, a
  sheet's `texture`, sprite_ui's, a level's `map`), each through `path_resolve` with the
  file's directory: tilemap's `tilemap_resolve` and `.kbf`'s join become uses of it.
- **A path a program builds at run time** (Lua's `kim(file, screen)`, a string bound to
  `image=`) is resolved where it is handed in, against the base in the table above.

### Mounts anywhere, held where they are given

`IoQueue::mount_dir_at` (Krome slice 9, milestone 4) becomes the namespace's own mount: a
directory or a pack at any path under `/assets` (or `/user`). The newest mount at a path wins,
as mounts do now.

A mount can be **held**, as `mount_dir_at`'s are: a path resolved from a file inside it may
not resolve to anything outside it. A skin under `/assets/skins/blue` that writes
`../../mygame/save.json` is refused, with its file and line. A module's own assets are not
held: `../stylepacks/brown.kimb` reaching across modules is the point.

With this, KR38 is small. `krome_dir_open(e, dir, "/assets/skins/blue", "main.kim")` mounts
the directory held, compiles its `.kim` files with their own paths, and opens the screen. The
skin writes `image "img/a.png"` and needs to know nothing of where it is. Two skins open at
once are two mounts.

### The CLI's filesystem and the files are one tree

The CLI's paths and the namespace's are the same paths. A node is one of two kinds, and says
which:

- **a file**: bytes (`/assets/krome/std.kimb`, a mounted directory's file). `ls` lists it,
  `cat` (new) gives its bytes, `print` its size and which mount it came from.
- **an object**: what a module's `CliMountDesc` lists and describes, and patches, as now.

An object has no bytes of its own: `cat` of one is refused, naming what it is ("`/krome/form`
is an object: `print` describes it"), unless its mount gives it a serialization, an optional
`read` beside `list`, `describe` and `patch` in `CliMountDesc` (Decided, 5).

`ls /assets` shows the mounts in the order they are searched. The asset views (`/textures`,
`/materials`, `/fonts`) stay where they are: they are what is loaded, not what is on disk, and
their entries name the absolute path of the file each came from.

## What changes, by module

| module | change |
|---|---|
| core | `path_resolve`, and `cli_resolve` on it; case folding for paths (`utf8.h`); `KV_CLI_PATH_MAX` gone |
| pack | `pack_normalize` keeps its job (a name inside an archive); `KV_PACK_PATH_MAX` gone; a pack's index found without regard to case; two entries that differ only in case refused when it is written |
| platform | `read_asset` takes `/assets/...` (and, for a while, a path with no `/`, as from the root); mounts at a path of any length (`IoMount`'s fixed arrays gone); held mounts; a directory mount's file found without regard to case on a filesystem that has it; `/assets` listed for the CLI; `KV_PLATFORM_PATH_MAX` buffers gone |
| asset, asset_render, anim, sprite_ui, level | identity is the resolved path, folded; `KV_ASSET_PATH_MAX` gone; each format's path fields through `path_resolve`; `.kbf`'s join replaced |
| tilemap | `tilemap_resolve` becomes `path_resolve` |
| kimb, kim | `KimbType::Path`; resolved at compile; `kimc check` reports a path above its root or its mount |
| krome | reads absolute paths from `.kimb`; Lua's paths resolved against the script; `krome_dir` |
| goldberg, kimc | `--root NAME=DIR` stays, as "mount DIR at `/assets/NAME`", which is what it already means; goldberg refuses, at cook time, two files of one module whose paths differ only in case |
| cli | `cat`; file nodes; `CliMountDesc::read`; `ls /assets` |
| every module | each function that takes a path takes one of any length, and each that hands one back says its whole length (as `krome_model_text` now does) or grows its own buffer |

## Migration

Every `.kim`, material, sheet and sprite_ui document in the tree writes paths from the asset
root, with no leading `/`. Read by the rule above, `kromedemo/skin.png` written in
`/assets/kromedemo/gallery.kim` would be `/assets/kromedemo/kromedemo/skin.png`.

No format version (Decided, 6). Each format changes meaning in the commit that changes it,
and that commit is marked as breaking. A tool rewrites a file's paths to the new form:
relative where the target is in the same module, absolute (`/assets/krome/std`) where it is
not. The engine's own files are rewritten in the slice that builds this; a project's are its
own to run the tool on.

## Decided

Nov 27, 2026, by @starekrow:

1. **`use` keeps the module syntax.** `use "krome/std"` names a module's prelude and is
   `/assets/krome/std.kimb` from any file, as a bare import is a package in most languages.
   A `use` is never read as a path. Every other path field is read where it is written.
2. **A program mounts the directories it wants its documents to reach.** Cover art beside the
   music is shown by mounting each library root (held) at a path of the program's choosing,
   `/media/<root>` say, and binding `image=@cover` to a path under it. An OS path is never in a
   document, and a document reaches only what its program mounted.
3. **Asset paths are not case-sensitive.** A path finds its file whatever the case of either,
   in a pack and in a directory, on every OS, so a path that works from the dev tree works
   from the pack. Two files of one module whose paths differ only in case are an error when
   they are cooked or packed, naming both. Folding is Unicode's simple case folding of each
   segment. OS paths keep their filesystem's rules; this is the asset tree's.
4. **No limit on a path's length.** Every function in the engine that takes a path takes one
   of any length, and every one that hands one back says its whole length or grows its own
   buffer: no fixed array holds a path. That reaches past this record's tree: `KV_ASSET_PATH_MAX`,
   `KV_PACK_PATH_MAX`, `KV_CLI_PATH_MAX`, `IoMount`'s arrays, `mount_dir_at`'s 63-byte prefix
   and `KV_PLATFORM_PATH_MAX` buffers all go. The OS's own limits still apply to an OS path,
   and are its error, said as such.
5. **`cat` of an object is refused**, naming it as an object, unless its mount gives a
   serialization (`CliMountDesc::read`).

6. **No format version** (Nov 28). Only a couple of projects outside the engine use these
   formats. Each format's change is marked as breaking in the history instead of being
   carried by a version and a second way of reading.

7. **Backslashes are separators** (Nov 28). `\` is read as `/` wherever a path is resolved, so
   a path a Windows developer writes as Windows writes it works in the macOS and Linux ports
   without a second thought. A name cannot hold a `\`.

Left open:

8. **Hot reload's lines.** goldberg's `changed PATH` become absolute paths; nothing else in the
   reload changes. Settled by the slice, not here.

## Not proposed

- **OS paths in documents.** A document reaches what is mounted, never the disk by name.
- **Globbing in the tree.** `glob.h` stays a matcher over names given to it.
- **Writing through the tree.** `/user` mounts are for reading a program's files by name;
  writing stays `io_write_file` on OS paths until something needs more.
- **Symbolic links of the tree's own.** A mount is the only way one place appears at another.

## Next

[Engine slice 15](../PRDs/Engine-Slice-15-PRD.md) (drafted Nov 27), whose first milestone is the small fixes above (an asset's
identity normalized, the stale comments), which stand whatever is decided here; then every
path-taking function of any length (Decided, 4), which the rest stands on; then
`path_resolve`, case folding and the namespace; then the formats, one module at a time, with
the rewriting tool; then the CLI. Krome slice 9's milestone 5 waits for the formats' milestone, and is then
a few hundred lines.
