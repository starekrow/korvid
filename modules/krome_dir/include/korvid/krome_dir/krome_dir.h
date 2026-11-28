// Korvid krome_dir: a skin from a directory (Krome slice 9, KR38). A program that lets its user
// drop a skin beside it opens it as a screen like any other:
//
//   KimErrors errs;
//   KromeSkin skin = krome_dir_open(e, {.dir = "/home/me/skins/blue", .name = "blue"}, &errs);
//   if (!skin.id) { ... errs: each mistake with its file and line ... }
//   Name main = krome_open(e, "/assets/skins/blue/main.kimb", "main");
//   ...
//   krome_close(e, main);
//   krome_dir_close(e, skin);
//
// What opening does:
// - The directory is mounted held (IoQueue::mount, IoMountHeld) at /assets/skins/<name>, or at
//   `at`: images, fonts, masks and scripts are read under it, and a link out of it is refused.
// - Every .kim in it is compiled (kim_compile) as the file at its place in the tree
//   (/assets/skins/blue/main.kim), held there: a path it writes that resolves outside the
//   place, or one made from a parameter, is a mistake at its line. Each is checked
//   (kimb_check) against its uses: the skin's own files, what Krome was given
//   (krome_provide), else the mounts. A `use` names a module, so a skin may use "krome/std"
//   or any prelude the program has; a binding (@cover) is the program's model.
// - With no mistake, each .kimb is given to Krome (krome_provide), and the program opens its
//   screens by their place. With any, nothing is given, the mount is taken away, and the id
//   is 0.
// - Watching (`watch`, the default): a .kim saved is compiled and checked again and given to
//   Krome, which rebuilds the screens that use it; one with mistakes is not given, so the
//   screens keep what they had, and the mistakes are logged and kept (krome_dir_errors).
//   Anything else saved is asset_reload's (an image, a script); fonts do not reload, as for
//   cooked screens.
//
// Not held: a skin's Lua runs in the screen's state as any screen's script does, and a node
// it makes may name an image anywhere in the tree. A program that does not trust a skin's
// code opens it with `scripts = false`, and a .kim with a `script` line is then a mistake.
// Closing takes the mount and the watch away; the documents Krome was given, and the images
// loaded, stay as any asset does.
#pragma once
#include "korvid/kimb/kimb.h"
#include "korvid/krome_dir/module.h"

namespace kv {

struct Engine;

struct KromeDirDesc {
    const char* dir     = nullptr; // the directory, an OS path
    const char* name    = nullptr; // its place is /assets/skins/<name>: one segment
    const char* at      = nullptr; // or a place of the program's own, under /assets (instead of name)
    bool        scripts = true;    // false: a `script` line is a mistake
    bool        watch   = true;    // take saved files again
};

// A skin open; 0 is none.
struct KromeSkin { u32 id = 0; };

// Opens the skin, as above. Main thread. `errors`, if given, gets every mistake (a directory
// that cannot be mounted is one, under the directory's name). Opening a place already open
// is a mistake: close it first.
KromeSkin krome_dir_open(Engine& e, const KromeDirDesc& desc, KimErrors* errors = nullptr);
// The skin's place in the tree ("/assets/skins/blue"); null for none.
const char* krome_dir_place(Engine& e, KromeSkin skin);
// The mistakes of the latest save that was not taken (watching); null for none, or when
// the latest was taken.
const KimErrors* krome_dir_errors(Engine& e, KromeSkin skin);
// Takes the watch and the mount away. Main thread. Screens opened from it are the program's
// to close.
void krome_dir_close(Engine& e, KromeSkin skin);

struct KromeDirStats {
    u32 open = 0;      // skins open
    u32 compiled = 0;  // .kim files compiled, at open and on a save
    u32 taken = 0;     // saves given to Krome
    u32 refused = 0;   // saves with mistakes, not given
    u32 reloaded = 0;  // other files saved, given to asset_reload
};
KromeDirStats krome_dir_stats(Engine& e);

} // namespace kv
