// Korvid krome_dir (krome_dir.h): a skin's directory mounted held, its .kim compiled in process,
// checked against what Krome would load it with, given to Krome, and watched.
#include "korvid/krome_dir/krome_dir.h"
#include "korvid/asset/reload.h"
#include "korvid/core/arena.h"
#include "korvid/core/array.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/name.h"
#include "korvid/core/path.h"
#include "korvid/core/phase.h"
#include "korvid/core/utf8.h"
#include "korvid/kim/kim.h"
#include "korvid/krome/krome.h"
#include "korvid/platform/fs_watch.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include <errno.h>
#include <string.h>

namespace kv {

namespace {

struct Skin {
    u32       id = 0;
    PathBuf   dir;              // the OS directory
    Name      place;            // "/assets/skins/blue"
    bool      scripts = true;
    FsWatcher watcher;
    u32       root = ~0u;       // the watcher's root, ~0u when not watched
    KimErrors last;             // the latest save not taken
    bool      has_last = false;
};

struct DirState {
    Engine*       e = nullptr;
    Array<Skin*>  skins;
    u32           next_id = 1;
    bool          waking = false; // the waker is registered
    KromeDirStats stats;
};

DirState* dir_state(Engine& e) { return engine_module_state_as<DirState>(e, "krome_dir"); }

Skin* find_skin(DirState& s, u32 id) {
    for (Skin* k : s.skins) if (k->id == id) return k;
    return nullptr;
}

// A name that outlives every error that points at it: errors carry pointers, not copies.
const char* lasting(const char* text) { return name_str(name_intern(text ? text : "")); }

bool ends_kim(const char* p) {
    usize n = strlen(p);
    return n > 4 && utf8_fold_equal(p + n - 4, ".kim");
}

// ---- compiling and checking --------------------------------------------------------------------

// A .kim compiled and not yet given: its .kimb's place and bytes.
struct Pending {
    Name      path; // "/assets/skins/blue/main.kimb"
    Array<u8> bytes;
};

void free_pending(Array<Pending>& list) {
    for (Pending& p : list) p.bytes.free();
    list.free();
}

// Compiles the .kim at `kim` (a tree path), read through the queue, so the held mount refuses a
// link out as it would an image.
bool compile_one(DirState& s, Skin& k, const char* kim, Array<Pending>& out, KimErrors& errs) {
    IoQueue* q = platform_io(*s.e);
    const char* file = lasting(kim);
    IoBytes text;
    i32 err = 0;
    if (!q || !q->read_now(file, &text, nullptr, &err)) {
        errs.add(file, 0, 0, "cannot be read (%s)", err == EACCES ? "a link out of the skin" : strerror(err));
        return false;
    }
    Array<u8> bytes{};
    bool ok = kim_compile((const char*)text.data, text.size, file, bytes, errs, 0, name_str(k.place));
    text.free();
    ++s.stats.compiled;
    if (!ok) { bytes.free(); return false; }
    LocalPath kimb;
    kimb.setf("%sb", file);
    out.push(Pending{name_intern(kimb.c_str()), bytes});
    return true;
}

struct CheckCtx {
    DirState*       s;
    Skin*           k;
    Array<Pending>* pending;
    Arena*          arena;
    KimErrors*      errs;
    struct Loaded { Name path; KimbFile* f; };
    Array<Loaded>   loaded;
};

// A .kimb by its place: the skin's pending, then what Krome was given, then the mounts.
const KimbFile* load(CheckCtx& c, const char* path) {
    for (const CheckCtx::Loaded& l : c.loaded) if (utf8_fold_equal(name_str(l.path), path)) return l.f;
    const char* name = lasting(path);
    const void* data = nullptr;
    usize size = 0;
    IoBytes read;
    for (const Pending& p : *c.pending)
        if (utf8_fold_equal(name_str(p.path), path)) { data = p.bytes.data; size = p.bytes.len; break; }
    if (!data) data = krome_provided(*c.s->e, path, &size);
    if (!data) {
        IoQueue* q = platform_io(*c.s->e);
        if (!q || !q->read_now(path, &read)) return nullptr; // the use's line says it is not there
        data = read.data;
        size = read.size;
    }
    KimbFile* f = arena_push<KimbFile>(*c.arena);
    if (!f) c.errs->add(name, 0, 0, "out of memory checking the skin");
    bool ok = f && kimb_read(data, size, &c.arena->a, *f, *c.errs, name);
    read.free();
    if (!ok) return nullptr;
    c.loaded.push(CheckCtx::Loaded{name_intern(path), f});
    return f;
}

const KimbFile* find_use(void* user, const char* use) {
    CheckCtx& c = *(CheckCtx*)user;
    LocalPath p, abs;
    p.setf("%s.kimb", use); // a module's prelude: "krome/std" is /assets/krome/std.kimb, as Krome reads it
    if (path_resolve("/assets", p.c_str(), abs) != PathError::None) return nullptr;
    return load(c, abs.c_str());
}

// Checks each pending .kimb against its uses, as Krome will load it. True when none has a
// mistake. Each error's names are made to outlive the readings they point into.
bool check(DirState& s, Skin& k, Array<Pending>& pending, KimErrors& errs) {
    Arena arena;
    usize total = 0;
    for (const Pending& p : pending) total += p.bytes.len;
    if (!arena_create(arena, total * 64 + (8u << 20), "krome_dir check", MemTag{})) {
        errs.add(name_str(k.place), 0, 0, "out of memory checking the skin");
        return false;
    }
    u32 before = errs.count, total_before = errs.total;
    CheckCtx c{&s, &k, &pending, &arena, &errs, {}};
    c.loaded.alloc = mem_general();
    for (const Pending& p : pending) {
        const KimbFile* f = load(c, name_str(p.path));
        if (!f) continue;
        if (!k.scripts && f->scripts)
            for (const JsonValue* v = json_first(f->doc, *f->scripts); v; v = json_next(f->doc, *v))
                errs.add(f->file, v->line, 0, "a script, and the skin is opened without scripts");
        KimbScope scope;
        if (kimb_scope(scope, *f, find_use, &c, errs)) kimb_check(scope, errs);
    }
    for (u32 i = before; i < errs.count; ++i) {
        errs.list[i].file = lasting(errs.list[i].file);
        if (errs.list[i].used_file) errs.list[i].used_file = lasting(errs.list[i].used_file);
    }
    c.loaded.free();
    arena_destroy(arena);
    return errs.total == total_before;
}

void give(DirState& s, Array<Pending>& pending) {
    for (const Pending& p : pending) krome_provide(*s.e, name_str(p.path), p.bytes.data, p.bytes.len);
}

struct ListCtx {
    DirState*       s;
    Skin*           k;
    Array<Pending>* pending;
    KimErrors*      errs;
};

bool list_one(void* user, const char* rel) {
    ListCtx& c = *(ListCtx*)user;
    if (!ends_kim(rel)) return true;
    LocalPath tree;
    tree.setf("%s/%s", name_str(c.k->place), rel);
    compile_one(*c.s, *c.k, tree.c_str(), *c.pending, *c.errs);
    return true;
}

// Every .kim in the skin compiled and checked; given when all are right.
bool take_all(DirState& s, Skin& k, KimErrors& errs) {
    Array<Pending> pending{};
    pending.alloc = mem_general();
    u32 before = errs.total;
    ListCtx c{&s, &k, &pending, &errs};
    i32 err = 0;
    if (io_list_files(k.dir.c_str(), list_one, &c, &err) < 0)
        errs.add(lasting(k.dir.c_str()), 0, 0, "cannot be listed (%s)", strerror(err));
    bool ok = errs.total == before && check(s, k, pending, errs);
    if (ok) give(s, pending);
    free_pending(pending);
    return ok;
}

void log_errors(const KimErrors& errs) {
    for (u32 i = 0; i < errs.count; ++i) {
        char line[400];
        errs.format_one(i, line, sizeof line);
        KV_ERROR("krome_dir", "%s", line);
    }
    if (errs.total > errs.count) KV_ERROR("krome_dir", "(and %u more)", errs.total - errs.count);
}

// ---- watching ----------------------------------------------------------------------------------

// A save heard: a .kim compiled, checked and given, or kept back with its mistakes; anything
// else asset_reload's.
void saved(DirState& s, Skin& k, const char* rel) {
    LocalPath tree;
    tree.setf("%s/%s", name_str(k.place), rel);
    if (!ends_kim(rel)) {
        u32 n = asset_reload(*s.e, tree.c_str());
        if (n) { s.stats.reloaded += n; engine_want_frame(*s.e); }
        return;
    }
    KimErrors errs;
    Array<Pending> pending{};
    pending.alloc = mem_general();
    bool ok = compile_one(s, k, tree.c_str(), pending, errs) && check(s, k, pending, errs);
    if (ok) {
        give(s, pending);
        ++s.stats.taken;
        k.has_last = false;
        KV_INFO("krome_dir", "%s taken again", tree.c_str());
    } else {
        ++s.stats.refused;
        k.last = errs;
        k.has_last = true;
        KV_WARN("krome_dir", "%s has mistakes: its screens keep what they had", tree.c_str());
        log_errors(errs);
    }
    free_pending(pending);
}

bool poll_skin(DirState& s, Skin& k) {
    if (k.root == ~0u) return false;
    bool any = false;
    for (const FsEvent& ev : k.watcher.poll()) {
        if (ev.kind == FsEventKind::Added || ev.kind == FsEventKind::Changed) { saved(s, k, ev.path); any = true; }
        else if (ev.kind == FsEventKind::Rescan) {
            KimErrors errs;
            if (!take_all(s, k, errs)) { k.last = errs; k.has_last = true; log_errors(errs); }
            any = true;
        }
    }
    return any;
}

bool poll_all(DirState& s) {
    bool any = false;
    for (u32 i = 0; i < s.skins.len; ++i) any |= poll_skin(s, *s.skins[i]);
    return any;
}

void state_watch(DirState& s) {
    PlatformWatch w(*s.e);
    for (Skin* k : s.skins) if (k->root != ~0u) w.add(k->watcher);
    platform_watch(*s.e, &s, w);
}

bool dir_wake(Engine&, void* user) {
    DirState& s = *(DirState*)user;
    bool any = poll_all(s);
    state_watch(s);
    return any;
}

void dir_pump(TickContext& ctx) { poll_all(ctx.state_as<DirState>()); }

void drop_skin(DirState& s, Skin* k) {
    if (k->watcher.is_open()) k->watcher.close();
    if (IoQueue* q = platform_io(*s.e)) q->unmount(name_str(k->place));
    k->dir.free();
    free_items(mem_general(), k);
}

bool dir_startup(Engine& e, ModuleInstance& self) {
    DirState* s = arena_push<DirState>(self.arena);
    if (!s) return false;
    s->e = &e;
    s->skins.alloc = mem_general();
    self.set_state(s);
    return true;
}

void dir_shutdown(Engine& e, ModuleInstance& self) {
    DirState* s = self.state_as<DirState>();
    if (!s) return;
    if (s->waking) { platform_unwatch(e, s); engine_remove_waker(e, dir_wake, s); }
    for (Skin* k : s->skins) drop_skin(*s, k);
    s->skins.free();
}

constinit const SystemDesc k_systems[] = {
    {.name = ".pump", .phase = Phase::Input, .fn = dir_pump, .main_thread = true, .runs = RunWhen::Always},
};

// The place a desc names: `at` resolved from /assets and under it, or /assets/skins/<name>.
bool place_of(const KromeDirDesc& d, PathBuf& out, const char** why) {
    if (d.at && d.at[0]) {
        if (path_resolve("/assets", d.at, out) != PathError::None || !path_within(out.c_str(), "/assets") ||
            !strcmp(out.c_str(), "/assets")) { *why = "is not a place under /assets"; return false; }
        return true;
    }
    const char* n = d.name;
    if (!n || !n[0] || !strcmp(n, ".") || !strcmp(n, "..") || strchr(n, '/') || strchr(n, '\\')) {
        *why = "needs a name of one segment, or a place";
        return false;
    }
    out.setf("/assets/skins/%s", n);
    return true;
}

} // namespace

KV_MODULE_DEFINE(krome_dir_module) = {
    .name     = "krome_dir",
    .systems  = k_systems,
    .startup  = dir_startup,
    .shutdown = dir_shutdown,
    .memory   = {.reserve = 16 * 1024},
};

KromeSkin krome_dir_open(Engine& e, const KromeDirDesc& desc, KimErrors* errors) {
    KimErrors local;
    KimErrors& errs = errors ? *errors : local;
    DirState* s = dir_state(e);
    IoQueue* q = platform_io(e);
    const char* dir = lasting(desc.dir);
    if (!s || !q) { errs.add(dir, 0, 0, "krome_dir or the platform is not up"); return {}; }
    LocalPath place;
    const char* why = nullptr;
    if (!desc.dir || !desc.dir[0]) { errs.add(dir, 0, 0, "no directory given"); return {}; }
    if (!place_of(desc, place, &why)) { errs.add(dir, 0, 0, "the skin %s", why); log_errors(errs); return {}; }
    for (Skin* k : s->skins)
        if (utf8_fold_equal(name_str(k->place), place.c_str())) {
            errs.add(dir, 0, 0, "%s is open already", place.c_str());
            log_errors(errs);
            return {};
        }
    i32 err = 0;
    if (!q->mount(desc.dir, place.c_str(), IoQueue::IoMountHeld, &err)) {
        errs.add(dir, 0, 0, "cannot be mounted at %s (%s)", place.c_str(), strerror(err));
        log_errors(errs);
        return {};
    }
    Skin* k = alloc_items<Skin>(mem_general());
    if (!k) { q->unmount(place.c_str()); errs.add(dir, 0, 0, "out of memory"); return {}; }
    *k = Skin{};
    k->dir.set(desc.dir);
    k->place = name_intern(place.c_str());
    k->scripts = desc.scripts;
    if (!take_all(*s, *k, errs)) {
        KV_ERROR("krome_dir", "the skin in %s does not open:", desc.dir);
        log_errors(errs);
        drop_skin(*s, k);
        return {};
    }
    k->id = s->next_id++;
    if (desc.watch) {
        if (k->watcher.open(FsWatchBackend::Auto, 0.25, 5.0, &err)) k->root = k->watcher.add_root(desc.dir, FsWatchBackend::Auto, &err);
        if (k->root == ~0u) KV_WARN("krome_dir", "%s is not watched (%s): saves are not taken", desc.dir, strerror(err));
    }
    s->skins.push(k);
    ++s->stats.open;
    if (!s->waking) s->waking = engine_add_watched_waker(e, dir_wake, s);
    state_watch(*s);
    KV_INFO("krome_dir", "the skin in %s is open at %s", desc.dir, place.c_str());
    return KromeSkin{k->id};
}

const char* krome_dir_place(Engine& e, KromeSkin skin) {
    DirState* s = dir_state(e);
    Skin* k = s ? find_skin(*s, skin.id) : nullptr;
    return k ? name_str(k->place) : nullptr;
}

const KimErrors* krome_dir_errors(Engine& e, KromeSkin skin) {
    DirState* s = dir_state(e);
    Skin* k = s ? find_skin(*s, skin.id) : nullptr;
    return k && k->has_last ? &k->last : nullptr;
}

void krome_dir_close(Engine& e, KromeSkin skin) {
    DirState* s = dir_state(e);
    if (!s) return;
    for (u32 i = 0; i < s->skins.len; ++i)
        if (s->skins[i]->id == skin.id) {
            Skin* k = s->skins[i];
            s->skins[i] = s->skins[s->skins.len - 1];
            --s->skins.len;
            drop_skin(*s, k);
            --s->stats.open;
            state_watch(*s);
            return;
        }
}

KromeDirStats krome_dir_stats(Engine& e) {
    DirState* s = dir_state(e);
    return s ? s->stats : KromeDirStats{};
}

} // namespace kv
