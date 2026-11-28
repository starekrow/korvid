# krome_dir

A Krome skin from a directory the program was handed: a user's download, a folder dropped
beside the program. The directory is mounted held at a place of its own, its `.kim` files
compiled in process and checked, and its saves taken again while it runs (Krome slice 9,
KR38). A module of its own, depending on `kim`, so a program that opens only cooked screens
does not link the compiler.

## How it works

`krome_dir_open(e, {.dir, .name}, &errors)`:

1. **Mounted held** at `/assets/skins/<name>` (or `.at`, a place under `/assets` of the
   program's own): `IoQueue::mount` with `IoMountHeld`, so a file whose real path, its links
   resolved, is not inside the directory is refused.
2. **Compiled held.** Each `.kim` under the directory is read through the mount and compiled
   (`kim_compile`) as the file at its place, `/assets/skins/blue/main.kim`, with that place as
   `within`: a path it writes is read where it is written, and one that resolves outside the
   place, or is made from a parameter, is a mistake at its line.
3. **Checked** (`kimb_check`) against its uses as Krome will load it: the skin's own files,
   then what Krome was given (`krome_provided`), then the mounts. A `use` names a module, so a
   skin may use `krome/std` or any prelude the program has.
4. **Given** to Krome (`krome_provide`), each `.kimb` at its place. The program opens a screen
   by it: `krome_open(e, "/assets/skins/blue/main.kimb", "main")`. With any mistake, nothing
   is given, the mount is taken away, and the program has every mistake with its file and
   line.

**Saves.** An `FsWatch` on the directory, polled in the Input phase and by a watched waker,
so an idle window hears a save at once: a `.kim` saved is compiled and checked again and given
to Krome, which rebuilds each screen that uses it with its model, focus and scrolls kept. One
with mistakes is not given: the screens keep what they had, and `krome_dir_errors` has why.
Anything else saved goes to `asset_reload` (an image, a script). Fonts do not reload, as for
cooked screens.

**Closing** (`krome_dir_close`) takes the watch and the mount away. The documents given to
Krome and the images loaded stay, as any asset does; the program closes its screens.

## Using it

```cpp
KimErrors errs;
KromeSkin skin = krome_dir_open(e, {.dir = "/home/me/skins/blue", .name = "blue"}, &errs);
if (!skin.id) { for (u32 i = 0; i < errs.count; ++i) { char l[400]; errs.format_one(i, l, sizeof l); ... } }
Name main = krome_open(e, "/assets/skins/blue/main.kimb", "main");
```

`kromedemo --skin examples/kromedemo/skin` opens one made of the gallery's pieces.

| name | kind | notes |
|---|---|---|
| `krome_dir_module` | module | after `krome` in the module list |
| `KromeDirDesc` | struct | `dir`, `name` or `at`, `scripts` (false: a `script` line is a mistake), `watch` |
| `KromeSkin` | struct | a skin open; `id` 0 is none |
| `krome_dir_open(e, desc, errors)` | function | mounts, compiles, checks and gives, as above; main thread |
| `krome_dir_place(e, skin)` | function | its place, `/assets/skins/blue` |
| `krome_dir_errors(e, skin)` | function | the latest save's mistakes when it was not taken, else null |
| `krome_dir_close(e, skin)` | function | the watch and the mount taken away |
| `krome_dir_stats(e)` | function | `open`, `compiled`, `taken`, `refused`, `reloaded` |
| `krome_dir.pump` | system, phase Input, main thread, always | the watch polled |

## Not in this module

- **A skin's Lua held.** Its scripts run in the screen's state as any screen's, and a node a
  script makes may name an image anywhere in the tree. A program that does not trust a skin's
  code opens it with `scripts = false`.
- **Assets let go at close.** Nothing in the asset module frees one yet.
- **A skin from an archive.** A pack mounts at a place already (`IoQueue::mount`); compiling
  from one is a listing of its table, not done.
