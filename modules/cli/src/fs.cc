// The filesystem verbs: ls, cd, pwd, print, cat, patch. A path is resolved against the
// session's working directory, its first component picks a mount, and the rest goes to
// the mount. The root lists the mounts.
#include "cli_internal.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/sort.h"
#include "korvid/core/memory.h"
#include <stdlib.h>
#include <string.h>

namespace kv {

namespace {

// Splits an absolute path into its mount and the relative rest ("" at the mount's root).
const CliMountDesc* mount_of(CliState& cli, const char* path, const char** rel) {
    if (path[0] != '/') return nullptr;
    const char* slash = strchr(path + 1, '/');
    usize len = slash ? (usize)(slash - path) : strlen(path);
    for (const CliMountDesc* m : cli.mounts)
        if (strlen(m->path) == len && strncmp(m->path, path, len) == 0) {
            *rel = slash ? slash + 1 : "";
            return m;
        }
    return nullptr;
}

// A name and its summary as the mount gave them, of any length (a path's), copied to scratch.
struct Entry { const char* name; const char* summary; };

const char* scratch_copy(const char* s) {
    usize n = strlen(s);
    char* c = (char*)alloc_in(mem_scratch(), n + 1, 1);
    memcpy(c, s, n + 1);
    return c;
}

struct Collect {
    Array<Entry>* out;
    u32 cap;
    u32 total = 0;
};

bool collect_emit(void* user, const char* name, const char* summary) {
    Collect& c = *(Collect*)user;
    ++c.total;
    if (c.out->len >= c.cap) return c.total <= c.cap + 1000; // count a little past the cap, then stop
    c.out->push(Entry{scratch_copy(name), scratch_copy(summary ? summary : "")});
    return true;
}

int entry_compare(const void* a, const void* b) { return strcmp(((const Entry*)a)->name, ((const Entry*)b)->name); }

// What a path is: the root, a mount's root, a directory the parent lists, a leaf, or nothing.
enum class Node { None, Root, Dir, Leaf };

struct Probe { const char* want; Node found; };
bool probe_emit(void* user, const char* name, const char*) {
    Probe& p = *(Probe*)user;
    usize n = strlen(name);
    bool dir = n && name[n - 1] == '/';
    if (dir) --n;
    if (strlen(p.want) == n && strncmp(p.want, name, n) == 0) { p.found = dir ? Node::Dir : Node::Leaf; return false; }
    return true;
}

Node classify(CliContext& ctx, CliState& cli, const char* path) {
    if (strcmp(path, "/") == 0) return Node::Root;
    const char* rel = nullptr;
    const CliMountDesc* m = mount_of(cli, path, &rel);
    if (!m) return Node::None;
    if (!rel[0]) return Node::Dir;
    // Ask the parent directory for the last component.
    const char* last = strrchr(rel, '/');
    LocalPath parent;
    parent.set(rel, last ? (usize)(last - rel) + 1 : 0); // includes the slash
    Probe p{last ? last + 1 : rel, Node::None};
    m->list(ctx, parent.c_str(), probe_emit, &p);
    return p.found;
}

void list_dir(CliContext& ctx, CliState& cli, const char* path, u32 cap) {
    MemScope scope;
    Array<Entry> entries = array_in<Entry>(mem_scratch());
    Collect col{&entries, cap};
    if (strcmp(path, "/") == 0) {
        for (const CliMountDesc* m : cli.mounts) {
            LocalPath name;
            name.setf("%s/", m->path + 1);
            collect_emit(&col, name.c_str(), "");
        }
    } else {
        const char* rel = nullptr;
        const CliMountDesc* m = mount_of(cli, path, &rel);
        if (!m) { ctx.fail("no such path: %s", path); return; }
        LocalPath dir;
        dir.setf("%s%s", rel, rel[0] ? "/" : "");
        m->list(ctx, dir.c_str(), collect_emit, &col);
    }
    if (entries.len > 1) kv::sort(entries.data, entries.len, sizeof(Entry), entry_compare);
    u32 width = 0;
    for (const Entry& e : entries) { u32 w = (u32)strlen(e.name); if (w > width) width = w; }
    if (width > 40) width = 40;
    for (const Entry& e : entries) {
        if (e.summary[0]) ctx.print("%-*s  %s", (int)width, e.name, e.summary);
        else ctx.print("%s", e.name);
    }
    if (col.total > entries.len) {
        if (col.total > cap + 1000) ctx.print("... and more than %u more (ls -n N for a longer listing)", col.total - entries.len);
        else ctx.print("... and %u more (ls -n N for a longer listing)", col.total - entries.len);
    }
    if (entries.len == 0 && col.total == 0) ctx.print("(empty)");
}

} // namespace

void cli_fs_ls(CliContext& ctx, Span<const char* const> args) {
    CliState& cli = *cli_state(*ctx.engine);
    u32 cap = 200;
    const char* target = nullptr;
    for (u32 i = 0; i < args.len; ++i) {
        if (strcmp(args[i], "-n") == 0 && i + 1 < args.len) { if (!cli_arg_u32(ctx, args[++i], "count", &cap)) return; }
        else if (target) { ctx.fail("usage: ls [-n N] [path]"); return; }
        else target = args[i];
    }
    LocalPath path;
    if (!cli_resolve(ctx, target ? target : ".", path)) return;
    Node n = classify(ctx, cli, path.c_str());
    if (n == Node::None) { ctx.fail("no such path: %s", path.c_str()); return; }
    if (n == Node::Leaf) { cli_fs_print(ctx, Span<const char* const>(&target, 1)); return; }
    list_dir(ctx, cli, path.c_str(), cap);
}

void cli_fs_cd(CliContext& ctx, Span<const char* const> args) {
    CliState& cli = *cli_state(*ctx.engine);
    if (args.len > 1) { ctx.fail("usage: cd [path]"); return; }
    if (!ctx.cwd) { ctx.fail("no session to change directory in"); return; }
    LocalPath path;
    if (!cli_resolve(ctx, args.len ? args[0] : "/", path)) return;
    Node n = classify(ctx, cli, path.c_str());
    if (n == Node::None) { ctx.fail("no such path: %s", path.c_str()); return; }
    if (n == Node::Leaf) { ctx.fail("not a directory: %s", path.c_str()); return; }
    ctx.cwd->set(path.c_str(), path.len());
    ctx.print("%s", ctx.cwd->c_str());
}

void cli_fs_pwd(CliContext& ctx, Span<const char* const>) {
    ctx.print("%s", ctx.cwd && !ctx.cwd->empty() ? ctx.cwd->c_str() : "/");
}

void cli_fs_print(CliContext& ctx, Span<const char* const> args) {
    CliState& cli = *cli_state(*ctx.engine);
    if (args.len == 0) { ctx.fail("usage: print <path>..."); return; }
    for (const char* arg : args) {
        LocalPath path;
        if (!cli_resolve(ctx, arg, path)) return;
        if (strcmp(path.c_str(), "/") == 0) { list_dir(ctx, cli, path.c_str(), 200); continue; }
        const char* rel = nullptr;
        const CliMountDesc* m = mount_of(cli, path.c_str(), &rel);
        if (!m) { ctx.fail("no such path: %s", path.c_str()); return; }
        if (m->describe && m->describe(ctx, rel)) continue;
        if (ctx.failed) return;
        Node n = classify(ctx, cli, path.c_str());
        if (n == Node::Dir) { list_dir(ctx, cli, path.c_str(), 200); continue; }
        ctx.fail("no such path: %s", path.c_str());
        return;
    }
}

// A node's bytes (engine slice 15, P12): a file's, as it is. On a TCP session the bytes are
// framed (`bytes N`, then N bytes); elsewhere they come as hex lines. A node of a mount of
// objects (one with no `read`: /krome, /ktables) is refused, a directory there included:
// print describes it.
void cli_fs_cat(CliContext& ctx, Span<const char* const> args) {
    CliState& cli = *cli_state(*ctx.engine);
    if (args.len != 1) { ctx.fail("usage: cat <path>"); return; }
    LocalPath path;
    if (!cli_resolve(ctx, args[0], path)) return;
    Node n = classify(ctx, cli, path.c_str());
    if (n == Node::None) { ctx.fail("no such path: %s", path.c_str()); return; }
    const char* rel = nullptr;
    const CliMountDesc* m = n == Node::Root ? nullptr : mount_of(cli, path.c_str(), &rel);
    if (m && !m->read) { ctx.fail("%s is an object: print describes it", path.c_str()); return; }
    if (n != Node::Leaf) { ctx.fail("%s is a directory: ls lists it", path.c_str()); return; }
    if (!m->read(ctx, rel) && !ctx.failed) ctx.fail("cannot read %s", path.c_str());
}

void cli_fs_patch(CliContext& ctx, Span<const char* const> args) {
    CliState& cli = *cli_state(*ctx.engine);
    if (args.len < 2) { ctx.fail("usage: patch <path> <value>..."); return; }
    LocalPath path;
    if (!cli_resolve(ctx, args[0], path)) return;
    const char* rel = nullptr;
    const CliMountDesc* m = mount_of(cli, path.c_str(), &rel);
    if (!m) { ctx.fail("no such path: %s", path.c_str()); return; }
    if (!m->patch) { ctx.fail("%s is read-only", m->path); return; }
    if (!m->patch(ctx, rel, Span<const char* const>(args.data + 1, args.len - 1)) && !ctx.failed) ctx.fail("cannot patch %s", path.c_str());
}

} // namespace kv
