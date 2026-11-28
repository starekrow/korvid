// Korvid platform: `/assets` and `/user` in the CLI's tree (engine slice 15, P12). The tree
// the IoQueue reads from, as a person looks at it: every mount's directory merged, the newest
// mount's file the one shown where two have a name, and a mount's place a directory.
//
//   ls /assets/krome          std.kimb  4211 bytes ...
//   print /assets             the mounts, in the order they are searched
//   print /assets/krome/std.kimb   its size, and the mount it is read from
//   cat /assets/krome/std.kimb     its bytes
#include "platform_parts.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/core/os_error.h"
#include "korvid/core/path.h"
#include "korvid/core/utf8.h"
#include "korvid/core/memory.h"
#include <string.h>

namespace kv {

namespace {

// The names already given, by their folded hash: a name a newer mount gave hides an older's.
struct Merge {
    CliEmitFn  emit;
    void*      user;
    bool       more = true;
    Array<u64> seen{};
    ~Merge() { seen.free(); }
    void add(const char* name, const char* summary) {
        if (!more) return;
        u64 h = utf8_fold_hash(name);
        for (u64 s : seen) if (s == h) return;
        seen.push(h);
        more = emit(user, name, summary);
    }
};

void merge_one(void* user, const char* name, u64 size) {
    Merge& m = *(Merge*)user;
    usize n = strlen(name);
    if (n && name[n - 1] == '/') { m.add(name, ""); return; }
    char summary[48];
    format(summary, sizeof summary, "%llu bytes", (unsigned long long)size);
    m.add(name, summary);
}

void tree_list(CliContext& ctx, const char* top, const char* dir, CliEmitFn emit, void* user) {
    IoQueue* q = platform_io(*ctx.engine);
    if (!q) return;
    LocalPath tree; // "/assets/krome/", '/' ended
    tree.setf("%s/%s", top, dir);
    if (tree.c_str()[tree.len() - 1] != '/') tree.append('/');
    Merge m{emit, user};
    LocalPath name;
    for (u32 i = q->mount_count(); i-- > 0 && m.more;) {
        // A mount whose place is below this directory: the next of its place's names.
        const char* place = q->mount_place_of(i);
        if (!strncmp(place, tree.c_str(), tree.len())) {
            const char* rest = place + tree.len();
            const char* slash = strchr(rest, '/');
            name.set(rest, slash ? (usize)(slash - rest) : strlen(rest));
            name.append('/');
            m.add(name.c_str(), "");
            continue;
        }
        q->list_now(i, tree.c_str(), merge_one, &m);
    }
}

bool tree_describe(CliContext& ctx, const char* top, const char* rel) {
    IoQueue* q = platform_io(*ctx.engine);
    if (!q) return false;
    if (!rel[0]) {
        u32 shown = 0;
        for (u32 i = q->mount_count(); i-- > 0;) {
            const char* place = q->mount_place_of(i);
            usize n = strlen(top);
            if (strncmp(place, top, n) != 0 || (place[n] && place[n] != '/')) continue;
            ctx.print("%-20s %s %s", place, q->mount_table(i) ? "pack" : "directory", q->mount_source(i));
            ++shown;
        }
        if (!shown) ctx.print("nothing mounted at %s", top);
        return true;
    }
    LocalPath path;
    path.setf("%s/%s", top, rel);
    u64 size = 0;
    i32 at = q->locate(path.c_str(), &size);
    if (at < 0) return false; // a directory, or nothing: the listing says which
    ctx.print("%s: %llu bytes, read from the %s %s (at %s)", path.c_str(), (unsigned long long)size, q->mount_table((u32)at) ? "pack" : "directory",
              q->mount_source((u32)at), q->mount_place_of((u32)at));
    return true;
}

bool tree_read(CliContext& ctx, const char* top, const char* rel) {
    IoQueue* q = platform_io(*ctx.engine);
    if (!q) return false;
    LocalPath path;
    path.setf("%s/%s", top, rel);
    IoBytes b;
    i32 err = 0;
    if (!q->read_now(path.c_str(), &b, nullptr, &err)) { ctx.fail("cannot read %s: %s", path.c_str(), os_error_text(err)); return false; }
    ctx.bytes(b.data, b.size);
    b.free();
    return true;
}

} // namespace

void platform_assets_list(CliContext& ctx, const char* dir, CliEmitFn emit, void* user) { tree_list(ctx, "/assets", dir, emit, user); }
bool platform_assets_describe(CliContext& ctx, const char* rel) { return tree_describe(ctx, "/assets", rel); }
bool platform_assets_read(CliContext& ctx, const char* rel) { return tree_read(ctx, "/assets", rel); }
void platform_user_list(CliContext& ctx, const char* dir, CliEmitFn emit, void* user) { tree_list(ctx, "/user", dir, emit, user); }
bool platform_user_describe(CliContext& ctx, const char* rel) { return tree_describe(ctx, "/user", rel); }
bool platform_user_read(CliContext& ctx, const char* rel) { return tree_read(ctx, "/user", rel); }

} // namespace kv
