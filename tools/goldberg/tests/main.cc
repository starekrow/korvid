// goldberg, end to end: trees written to a temporary directory, the built tool run over
// them as a command line runs it, and what it decided read back from a dump.
#include "korvid/core/path.h"
#include "korvid/core/array.h"
#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"
#include "korvid/kim/kim.h"
#include "korvid/lok/level.h"
#include "korvid/mok/mok.h"
#include "korvid/platform/io.h"
#include "korvid/core/time.h"
#include "korvid/platform/module.h"
#include "korvid/platform/net.h"
#include "korvid/platform/process.h"
#include <initializer_list>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace {

using namespace kv;

struct Tree {
    LocalPath dir;
    char out[1200] = {};  // the last path asked for
    Array<char> text;

    bool make(const char* prefix) { return io_make_temp_dir(prefix, dir); }
    bool put(const char* rel, const char* content) {
        char path[1024], parent[1024];
        snprintf(path, sizeof path, "%s/%s", dir.c_str(), rel);
        snprintf(parent, sizeof parent, "%s", path);
        if (char* slash = strrchr(parent, '/')) { *slash = 0; io_make_dirs(parent); }
        return io_write_file(path, content, strlen(content));
    }
    const char* path(const char* rel) {
        if (snprintf(out, sizeof out, "%s/%s", dir.c_str(), rel) >= (int)sizeof out) out[0] = 0;
        return out;
    }
    // A file's text, valid until the next read.
    const char* read(const char* rel) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", dir.c_str(), rel);
        IoBytes b;
        text.len = 0;
        if (io_read_file(p, &b)) { memcpy(text.push_n(b.size), b.data, b.size); b.free(); }
        text.push(0);
        return text.data;
    }
    void free() { io_remove_tree(dir.c_str()); text.free(); }
};

// The goldberg beside this test, run with these words: its exit status, and what it
// wrote to both streams in g_out and g_err.
Array<char> g_out, g_err;
int gb_run(const char* const* words, u32 n) {
    LocalPath exe;
    if (!platform_exe_dir(exe)) return -100;
    exe.appendf("goldberg");
    Array<const char*> argv{};
    argv.push(exe.c_str());
    for (u32 i = 0; i < n; ++i) argv.push(words[i]);
    ProcessDesc d;
    d.argv = Span<const char* const>(argv.data, argv.len);
    Process p;
    g_out.len = g_err.len = 0;
    if (!p.spawn(d)) { KV_ERROR("test", "cannot run %s: %s", exe.c_str(), p.error); argv.free(); return -101; }
    bool out_open = true, err_open = true;
    char buf[4096];
    f64 start = time_now();
    while (out_open || err_open || p.running()) {
        bool any = false;
        if (out_open) { i32 r = p.read_out(buf, sizeof buf); if (r > 0) { memcpy(g_out.push_n(r), buf, (usize)r); any = true; } else if (r < 0) out_open = false; }
        if (err_open) { i32 r = p.read_err(buf, sizeof buf); if (r > 0) { memcpy(g_err.push_n(r), buf, (usize)r); any = true; } else if (r < 0) err_open = false; }
        if (time_now() - start > 60.0) { p.kill(); break; }
        if (!any) time_sleep(0.001);
    }
    g_out.push(0);
    g_err.push(0);
    int code = p.exited ? p.code : -102;
    p.close();
    argv.free();
    return code;
}
template <class... A>
int gb(A... words) {
    const char* const list[] = {words...};
    return gb_run(list, (u32)sizeof...(words));
}

bool has(const char* text, const char* line) { return strstr(text, line) != nullptr; }
u32 count(const char* text, const char* what) {
    u32 n = 0;
    for (const char* p = text; (p = strstr(p, what)); p += strlen(what)) ++n;
    return n;
}

void test_rules(TestCtx& c) {
    c.begin("goldberg rules");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg"));
    char root[600], dump[600], log[600], dump2[600];
    snprintf(root, sizeof root, "t=%s/assets", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
    snprintf(dump2, sizeof dump2, "%s/dump2.txt", t.dir.c_str());
    snprintf(log, sizeof log, "%s/log.jsonl", t.dir.c_str());

    t.put("assets/a.png", "a");
    t.put("assets/ui/hud.json", "{}");
    t.put("assets/ui/hud.png", "hud");
    t.put("assets/ships/big.png", "big");
    t.put("assets/ships/big.sheet", "sheet");
    t.put("assets/ships/ship.png", "ship");
    t.put("assets/notes/todo.txt", "todo");
    t.put("assets/weird.xyz", "?");
    t.put("assets/.hidden", "h");
    t.put("assets/ships/.swp", "s");
    t.put("assets/goldberg.berg", R"({
  // the module's rules
  "//": "a comment as a key",
  "meta": { "tags": ["base"] },
  "types": { "sheet": { "runtime": false } },
  "converters": {
    "cut": { "from": "sheet", "to": "texture", "shell": "tools/cut", "args": "{in} {work}", "outputs": ["{stem}_*.png"] }
  },
  "rules": [
    { "match": "*.sheet",  "meta": { "type": "sheet" } },
    { "match": "ui/**",    "meta": { "filter": "nearest", "tags": ["ui"] } },
    { "match": "notes/**", "meta": { "cook": false } },
    { "match": "*.png",    "meta": { "atlas": { "pad": 2, "group": "main" } } }
  ]
})");
    t.put("assets/ui/goldberg.berg", R"({ "rules": [ { "match": "*.png", "meta": { "filter": null, "atlas": { "pad": 4 }, "tags": ["-base", "hud"] } } ] })");
    t.put("assets/ships/ship.berg", R"({
  "meta": { "type": "texture.color.srgb", "pivot": [0.5, 0.8] },
  "rules": [ { "match": "ship.png", "meta": { "land": false } } ]
})");

    KV_CHECK(c, gb("cook", "--root", root, "--project", t.dir.c_str(), "--dump", dump, "--log", log, "--watch", "none") == 0);
    const char* d = t.read("dump.txt");
    // Conventions, the root's rules, and the order they are laid in.
    KV_CHECK(c, has(d, "file t:a.png copy type=texture path=copy lands=yes out=t/a.png atlas={group=\"main\", pad=2} tags=base #"));
    KV_CHECK(c, has(d, "file t:ui/hud.json copy type=data path=copy lands=yes out=t/ui/hud.json filter=\"nearest\" tags=base,ui #"));
    // A nearer directory wins: null removes a key, an object merges key by key, tags are a set.
    KV_CHECK(c, has(d, "file t:ui/hud.png copy type=texture path=copy lands=yes out=t/ui/hud.png atlas={group=\"main\", pad=4} tags=ui,hud #"));
    // A converter in scope takes a type the game does not read to one it does.
    KV_CHECK(c, has(d, "file t:ships/big.sheet convert type=sheet path=cut lands=no tags=base #"));
    // A sidecar speaks for its stem; a rule in it narrows by full name; land overrides the type.
    KV_CHECK(c, has(d, "file t:ships/ship.png keep type=texture.color.srgb lands=no atlas={group=\"main\", pad=2} pivot=[0.5, 0.8] tags=base #"));
    KV_CHECK(c, has(d, "file t:ships/big.png copy type=texture path=copy lands=yes out=t/ships/big.png atlas="));
    KV_CHECK(c, has(d, "file t:notes/todo.txt ignore #"));
    // No type: the fallback copies it and warns.
    KV_CHECK(c, has(d, "file t:weird.xyz copy path=copy lands=yes out=t/weird.xyz tags=base warn #"));
    // Rule files are known and never cooked; hidden files are not seen at all.
    KV_CHECK(c, has(d, "file t:goldberg.berg rules #") && has(d, "file t:ships/ship.berg rules #") && !has(d, "hidden") && !has(d, ".swp"));
    // One settle, after every rule file was read: each file solved once.
    KV_CHECK(c, count(d, "\nsettle ") == 1 && has(d, "settle solved=8 changed=") && count(d, "request hash") == 11 && count(d, "+text") == 3);

    // The log replays to the same session with no file system under it.
    KV_CHECK(c, gb("replay", log, "--dump", dump2) == 0);
    {
        IoBytes a, b;
        KV_CHECK(c, io_read_file(dump, &a) && io_read_file(dump2, &b) && a.size == b.size && memcmp(a.data, b.data, a.size) == 0);
        a.free(); b.free();
    }
    // Moving the tree away changes nothing about the replay.
    char moved[600];
    snprintf(moved, sizeof moved, "%s/assets-gone", t.dir.c_str());
    KV_CHECK(c, rename(t.path("assets"), moved) == 0 && gb("replay", log, "--dump", dump2) == 0);
    {
        IoBytes a, b;
        KV_CHECK(c, io_read_file(dump, &a) && io_read_file(dump2, &b) && a.size == b.size && memcmp(a.data, b.data, a.size) == 0);
        a.free(); b.free();
    }
    KV_CHECK(c, rename(moved, t.path("assets")) == 0);

    // Rules change under a running session. Added to the log by hand: the ui directory's
    // rule file is saved with a different rule, then the sidecar is deleted.
    {
        IoBytes old;
        KV_CHECK(c, io_read_file(log, &old));
        Array<char> more{};
        memcpy(more.push_n(old.size), old.data, old.size);
        old.free();
        const char* extra =
            "{\"kind\": \"file-changed\", \"root\": 1, \"path\": \"ui/goldberg.berg\"}\n"
            "{\"kind\": \"hashed\", \"root\": 1, \"path\": \"ui/goldberg.berg\", \"size\": 1, \"mtime\": 1, \"hash\": \"00000000000000000000000000000000000000000000000000000000000000aa\", "
            "\"text\": \"{ \\\"rules\\\": [ { \\\"match\\\": \\\"*.png\\\", \\\"meta\\\": { \\\"filter\\\": \\\"linear\\\" } } ] }\"}\n"
            "{\"kind\": \"settle\"}\n"
            "{\"kind\": \"file-removed\", \"root\": 1, \"path\": \"ships/ship.berg\"}\n"
            "{\"kind\": \"settle\"}\n"
            // The same text again, a different time: hashes decide, and nothing is solved.
            "{\"kind\": \"file-changed\", \"root\": 1, \"path\": \"goldberg.berg\"}\n";
        memcpy(more.push_n(strlen(extra)), extra, strlen(extra));
        char log2[600];
        snprintf(log2, sizeof log2, "%s/log2.jsonl", t.dir.c_str());
        KV_CHECK(c, io_write_file(log2, more.data, more.len));
        more.free();
        KV_CHECK(c, gb("replay", log2, "--dump", dump2) == 1); // not stable: the last hash was never answered
        d = t.read("dump2.txt");
        // The directory's rule file re-solves exactly the files under it, and only the
        // one whose answer is different counts as changed.
        KV_CHECK(c, has(d, "settle solved=2 changed=t:ui/hud.png\n"));
        KV_CHECK(c, has(d, "file t:ui/hud.png copy type=texture path=copy lands=yes out=t/ui/hud.png atlas={group=\"main\", pad=2} filter=\"linear\" tags=base,ui #"));
        // The sidecar gone: its stem re-solved, and nothing else in the directory.
        KV_CHECK(c, has(d, "settle solved=1 changed=t:ships/ship.png\n") && !has(d, "ship.berg rules"));
        KV_CHECK(c, has(d, "file t:ships/ship.png copy type=texture path=copy lands=yes out=t/ships/ship.png atlas={group=\"main\", pad=2} tags=base #"));
        KV_CHECK(c, count(d, "\nsettle ") == 3);
    }

    // explain: the same answer, with who decided.
    char ex[600];
    snprintf(ex, sizeof ex, "%s/explain.txt", t.dir.c_str());
    KV_CHECK(c, gb("explain", t.path("assets/ui/hud.png"), "--root", root, "--project", t.dir.c_str(), "--out", "OUT", "--dump", ex) == 0);
    d = t.read("explain.txt");
    KV_CHECK(c, has(d, "ui/hud.png\n") && has(d, "  type    texture                conventions: rule \"*.png\""));
    KV_CHECK(c, has(d, "/assets/ui/goldberg.berg: rule \"*.png\" (over ") && has(d, "/assets/goldberg.berg: rule \"*.png\")"));
    KV_CHECK(c, has(d, "  path    copy") && has(d, "  lands   yes                    texture is a runtime type") && has(d, "  output  OUT/t/ui/hud.png"));
    KV_CHECK(c, gb("explain", t.path("assets/ships/ship.png"), "--root", root, "--project", t.dir.c_str(), "--dump", ex) == 0);
    d = t.read("explain.txt");
    KV_CHECK(c, has(d, "  type    texture.color.srgb") && has(d, "ship.berg: meta (over conventions: rule \"*.png\")") && has(d, "  lands   no") && has(d, "ship.berg: rule \"ship.png\""));
    KV_CHECK(c, gb("explain", t.path("assets/ships/big.sheet"), "--root", root, "--project", t.dir.c_str(), "--dump", ex) == 0);
    d = t.read("explain.txt");
    KV_CHECK(c, has(d, "  path    cut") && has(d, "the only path from sheet to a runtime type") && has(d, "goldberg.berg: converter \"cut\""));
    KV_CHECK(c, gb("explain", t.path("assets/notes/todo.txt"), "--root", root, "--project", t.dir.c_str(), "--dump", ex) == 0);
    KV_CHECK(c, has(t.read("explain.txt"), "  cook    no") && has(t.text.data, "rule \"notes/**\""));
    KV_CHECK(c, gb("explain", t.path("assets/nope.png"), "--root", root) == 1);

    t.free();
}

void test_mistakes(TestCtx& c) {
    c.begin("goldberg mistakes");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-bad"));
    char root[600], dump[600];
    snprintf(root, sizeof root, "m=%s/assets", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
    t.put("assets/fine.png", "x");
    t.put("assets/bad/a.png", "x");
    t.put("assets/bad/deep/b.png", "x");
    t.put("assets/bad/goldberg.berg", "{\n  \"rules\": [\n  }\n");                 // does not parse
    t.put("assets/odd/c.png", "x");
    t.put("assets/odd/goldberg.berg", "{\n  \"meta\": {},\n  \"rule\": []\n}");     // an unknown key
    t.put("assets/two/d.sheet", "x");
    t.put("assets/two/goldberg.berg", R"({
  "types": { "sheet": {}, "frames": {} },
  "converters": {
    "cut":  { "from": "sheet", "to": "texture", "shell": "cut", "outputs": ["x.png"] },
    "hum":  { "from": "sheet", "to": "sound",   "shell": "hum", "outputs": "scan", "settle": 0.1 }
  },
  "rules": [
    { "match": "*.sheet",  "meta": { "type": "sheet" } },
    { "match": "*.frames", "meta": { "type": "frames" } },
    { "match": "*.what",   "meta": { "type": "mystery" } },
    { "match": "picked.sheet", "meta": { "to": "sound" } },
    { "match": "as-is.frames", "meta": { "land": true } }
  ]
})");
    t.put("assets/two/e.frames", "x");
    t.put("assets/two/f.what", "x");
    t.put("assets/two/picked.sheet", "x");
    t.put("assets/two/as-is.frames", "x");
    t.put("assets/conv/goldberg.berg", R"({ "converters": { "copy": { "from": "a", "to": "b", "shell": "x", "outputs": [] } } })");
    t.put("assets/conv/g.png", "x");

    KV_CHECK(c, gb("cook", "--root", root, "--project", t.dir.c_str(), "--dump", dump, "--watch", "none") == 1);
    const char* d = t.read("dump.txt");
    // A rule file that does not parse fails what it speaks for, with the file and the line, and nothing else.
    KV_CHECK(c, has(d, "file m:fine.png copy type=texture path=copy lands=yes out=m/fine.png #"));
    KV_CHECK(c, has(d, "file m:bad/a.png error error=") && has(d, "/assets/bad/goldberg.berg:3: ") && has(d, "file m:bad/deep/b.png error error="));
    KV_CHECK(c, has(d, "file m:odd/c.png error error=") && has(d, "/assets/odd/goldberg.berg:3: unknown key \"rule\""));
    // Two ways and no way are errors that say what to write; a named target picks one.
    KV_CHECK(c, has(d, "file m:two/d.sheet error type=sheet error=more than one way to cook a sheet: cut (pick it with { \"to\": \"texture\" }") && has(d, "; hum (pick it with { \"to\": \"sound\" }"));
    KV_CHECK(c, has(d, "file m:two/picked.sheet convert type=sheet to=sound path=hum lands=no #"));
    KV_CHECK(c, has(d, "file m:two/e.frames error type=frames error=nothing cooks a frames: it is not a runtime type"));
    KV_CHECK(c, has(d, "file m:two/as-is.frames copy type=frames path=copy lands=yes out=m/two/as-is.frames #"));
    KV_CHECK(c, has(d, "file m:two/f.what error type=mystery error=the type \"mystery\" is not declared"));
    KV_CHECK(c, has(d, "file m:conv/g.png error error=") && has(d, "\"copy\" is built in"));

    // A root that is not there, and no roots at all, are refused before anything runs.
    KV_CHECK(c, gb("cook", "--root", "x=/no/such/dir/anywhere") == 2 && gb("cook") == 2 && gb("cook", "--frobnicate") == 2);
    t.free();
}

void test_cook(TestCtx& c) {
    c.begin("goldberg cook");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-cook"));
    char root[600], out[600], dump[600], log[600], dump2[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
    snprintf(dump2, sizeof dump2, "%s/dump2.txt", t.dir.c_str());
    snprintf(log, sizeof log, "%s/log.jsonl", t.dir.c_str());
    t.put("assets/a.png", "the a");
    t.put("assets/ui/hud.json", "{ \"hud\": 1 }");
    t.put("assets/ui/big.bin", "0123456789");
    t.put("assets/notes/todo.txt", "todo");
    t.put("assets/goldberg.berg", R"({ "rules": [ { "match": "notes/**", "meta": { "cook": false } }, { "match": "*.bin", "meta": { "type": "data" } } ] })");

    // The first cook copies what lands, and nothing else: no rule file, nothing ignored.
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--dump", dump, "--log", log, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "goldberg: game: 4 files, 3 cooked, 0 clean, 0 failed"));
    KV_CHECK(c, strcmp(t.read("out/g/a.png"), "the a") == 0 && strcmp(t.read("out/g/ui/hud.json"), "{ \"hud\": 1 }") == 0 && strcmp(t.read("out/g/ui/big.bin"), "0123456789") == 0);
    KV_CHECK(c, !io_is_file(t.path("out/g/notes/todo.txt")) && !io_is_file(t.path("out/g/goldberg.berg")) && io_is_file(t.path("out/.goldberg")));
    KV_CHECK(c, io_is_file(t.path(".goldberg-state/out.json")));
    const char* d = t.read("dump.txt");
    KV_CHECK(c, has(d, "step g/a.png <- g:a.png clean") && has(d, "request copy g:a.png -> g/a.png") && count(d, "request copy") == 3 && count(d, "\nstep ") == 3);
    // No temporary file is left behind.
    KV_CHECK(c, !has(t.read("out/g/a.png"), "tmp"));

    // The log replays to the same graph and the same list of steps, with nothing under it.
    KV_CHECK(c, gb("replay", log, "--dump", dump2) == 0);
    {
        IoBytes a, b;
        KV_CHECK(c, io_read_file(dump, &a) && io_read_file(dump2, &b) && a.size == b.size && memcmp(a.data, b.data, a.size) == 0);
        a.free(); b.free();
    }

    // A second cook of an unchanged tree runs no step and reads no source, and leaves the
    // state as it found it: not written again.
    IoStat before{}, after{};
    KV_CHECK(c, io_stat_file(t.path(".goldberg-state/out.json"), &before));
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--dump", dump, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "goldberg: game: 4 files, 0 cooked, 3 clean, 0 failed"));
    d = t.read("dump.txt");
    KV_CHECK(c, count(d, "request copy") == 0 && count(d, "request hash") == 1 && has(d, "request hash g:goldberg.berg +text"));
    KV_CHECK(c, io_stat_file(t.path(".goldberg-state/out.json"), &after) && after.mtime_ns == before.mtime_ns && after.size == before.size);

    // One source changes: one step runs.
    t.put("assets/a.png", "the a, changed");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--dump", dump, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "4 files, 1 cooked, 2 clean, 0 failed") && strcmp(t.read("out/g/a.png"), "the a, changed") == 0);
    // Written again with the same bytes: hashed, since its time moved, and not cooked.
    t.put("assets/a.png", "the a, changed");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--dump", dump, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "4 files, 0 cooked, 3 clean, 0 failed") && has(t.read("dump.txt"), "request hash g:a.png"));

    // An output someone deleted, and one someone changed, are cooked again.
    KV_CHECK(c, io_remove(t.path("out/g/ui/hud.json")));
    t.put("out/g/ui/big.bin", "tampered with");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "4 files, 2 cooked, 1 clean, 0 failed") && strcmp(t.read("out/g/ui/hud.json"), "{ \"hud\": 1 }") == 0 && strcmp(t.read("out/g/ui/big.bin"), "0123456789") == 0);

    // A source deleted while goldberg was not running: the next cook's scan of the output
    // tree removes what it made, and the directory it leaves empty. So with a file that
    // nothing here ever cooked.
    KV_CHECK(c, io_remove(t.path("assets/ui/hud.json")) && io_remove(t.path("assets/ui/big.bin")));
    t.put("out/g/stray/left.txt", "nobody's");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "moved g/ui/hud.json to the attic (its source g:ui/hud.json is gone)") && has(g_out.data, "moved g/stray/left.txt to the attic (nothing here cooks to it)"));
    KV_CHECK(c, has(g_out.data, "2 files, 0 cooked, 1 clean, 0 failed, 3 to the attic"));
    // Nothing cooked, and the state is written: it no longer knows the files that went.
    KV_CHECK(c, !has(t.read(".goldberg-state/out.json"), "g:ui/hud.json") && has(t.read(".goldberg-state/out.json"), "g:a.png"));
    KV_CHECK(c, !io_is_file(t.path("out/g/ui/hud.json")) && !io_is_dir(t.path("out/g/ui")) && !io_is_dir(t.path("out/g/stray")) && io_is_file(t.path("out/g/a.png")));
    // Nothing was deleted: each file is in the attic, under this run's folder, at its own
    // path. A cook says so on its way out, every time, until someone empties it.
    KV_CHECK(c, has(g_err.data, "goldberg found files in the attic: ") && has(g_err.data, "/out/.goldberg.attic"));
    {
        char attic[700];
        snprintf(attic, sizeof attic, "%s/out/.goldberg.attic", t.dir.c_str());
        struct Found { u32 n; bool hud, bin, stray; char first[300]; } found{};
        io_list_files(attic, [](void* user, const char* rel) {
            Found* f = (Found*)user;
            if (!f->n++) snprintf(f->first, sizeof f->first, "%s", rel);
            if (strstr(rel, "/g/ui/hud.json")) f->hud = true;
            if (strstr(rel, "/g/ui/big.bin")) f->bin = true;
            if (strstr(rel, "/g/stray/left.txt")) f->stray = true;
            return true;
        }, &found);
        KV_CHECK(c, found.n == 3 && found.hud && found.bin && found.stray);
        char rel[900];
        snprintf(rel, sizeof rel, "out/.goldberg.attic/%s", found.first);
        KV_CHECK(c, found.n && strlen(t.read(rel)) > 0);
    }
    // The attic is not part of the tree: the next cook leaves it alone and still says it is there.
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "2 files, 0 cooked, 1 clean, 0 failed (") && has(g_err.data, "goldberg found files in the attic"));
    KV_CHECK(c, gb("clean", "attic", "--out", out) == 0 && has(g_out.data, "emptied the attic") && !io_is_dir(t.path("out/.goldberg.attic")) && io_is_file(t.path("out/g/a.png")));
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && !has(g_err.data, "attic"));
    KV_CHECK(c, gb("clean", "attic", "--out", out) == 0 && has(g_out.data, "has no attic"));

    // A rule change that stops a file cooking takes its output away; one that starts it, brings it.
    t.put("assets/goldberg.berg", R"({ "rules": [ { "match": "*.png", "meta": { "cook": false } } ] })");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "2 files, 1 cooked, 0 clean, 0 failed, 1 to the attic") && !io_is_file(t.path("out/g/a.png")) && strcmp(t.read("out/g/notes/todo.txt"), "todo") == 0);
    // "out" moves a file's place in the tree: the old place is cleared.
    t.put("assets/goldberg.berg", R"({ "rules": [ { "match": "todo.txt", "meta": { "out": "docs/list.txt" } } ] })");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, strcmp(t.read("out/g/docs/list.txt"), "todo") == 0 && !io_is_file(t.path("out/g/notes/todo.txt")) && strcmp(t.read("out/g/a.png"), "the a, changed") == 0);

    // Two sources that cook to one place are an error naming both, and neither wins quietly.
    t.put("assets/b.png", "the b");
    t.put("assets/goldberg.berg", R"({ "rules": [ { "match": "b.png", "meta": { "out": "a.png" } } ] })");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 1);
    KV_CHECK(c, has(g_err.data, "g:a.png and g:b.png both cook to g/a.png") || has(g_err.data, "g:b.png and g:a.png both cook to g/a.png"));
    t.put("assets/goldberg.berg", "{}");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && strcmp(t.read("out/g/b.png"), "the b") == 0);
    // Two sources whose outputs differ only in case: one file to a pack, refused, naming both (P6).
    // A directory that folds case (APFS and NTFS as made) cannot hold the two: B.png is b.png.
    t.put("assets/B.png", "the other b");
    if (strcmp(t.read("assets/b.png"), "the b") == 0) {
        KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 1);
        KV_CHECK(c, has(g_err.data, "which differ only in case") && has(g_err.data, "g/b.png") && has(g_err.data, "g/B.png"));
        io_remove(t.path("assets/B.png"));
    } else {
        KV_INFO("test", "skipped: two names that differ only in case, on a directory that folds case");
        io_remove(t.path("assets/B.png"));
        t.put("assets/b.png", "the b");
    }
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);

    // The state deleted: always safe. Everything is cooked again, nothing is lost.
    KV_CHECK(c, io_remove(t.path(".goldberg-state/out.json")));
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, "3 files, 3 cooked, 0 clean, 0 failed") && strcmp(t.read("out/g/a.png"), "the a, changed") == 0);
    // And a state that is not one: the same.
    t.put(".goldberg-state/out.json", "not json at all");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && has(g_out.data, "3 files, 3 cooked"));

    // A source that cannot be read fails its own step and no other.
    KV_CHECK(c, io_make_dirs(t.path("assets/dir.png")));   // a directory with a file's name is not a file: not seen
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);

    // The output tree is only ever a directory that is goldberg's, new or empty.
    t.put("precious/thesis.txt", "years of work");
    char precious[600];
    snprintf(precious, sizeof precious, "%s/precious", t.dir.c_str());
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", precious, "--watch", "none") == 2);
    KV_CHECK(c, has(g_err.data, "is not a goldberg output tree") && strcmp(t.read("precious/thesis.txt"), "years of work") == 0);
    KV_CHECK(c, gb("clean", "--out", precious) == 2 && io_is_file(t.path("precious/thesis.txt")));

    // clean removes the tree and the state.
    KV_CHECK(c, gb("clean", "--out", out) == 0 && !io_is_dir(out) && !io_is_file(t.path(".goldberg-state/out.json")));
    KV_CHECK(c, gb("clean", "--out", out) == 0); // nothing there: nothing to do

    // With both watchers: the same cook.
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "poll") == 0 && has(g_out.data, "3 files, 3 cooked"));
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out) == 0 && has(g_out.data, "3 files, 0 cooked, 3 clean"));

    t.free();
}

// Shell converters: a script per step, a chain of two, and the script that streams.
// Paths of any length (engine slice 15, P2): a source whose asset path is 600 bytes, past the
// 199 the rows once held, is cooked, and clean the second time.
void test_long_paths(TestCtx& c) {
    c.begin("goldberg long paths");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-long"));
    char root[600], out[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    LocalPath deep, src, dst;
    for (u32 i = 0; i < 6; ++i) { for (u32 k = 0; k < 99; ++k) deep.append((char)('a' + i)); deep.append('/'); }
    deep.append("far.png");
    src.setf("assets/%s", deep.c_str());
    dst.setf("out/g/%s", deep.c_str());
    KV_CHECK(c, deep.len() > 590 && t.put(src.c_str(), "far"));
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && has(g_out.data, "1 cooked, 0 clean, 0 failed"));
    KV_CHECK(c, io_is_file(t.path(dst.c_str())) && strcmp(t.read(dst.c_str()), "far") == 0);
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && has(g_out.data, "0 cooked, 1 clean, 0 failed"));
    t.free();
}

void test_scripts(TestCtx& c) {
    c.begin("goldberg scripts");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-sh"));
    char root[600], out[600], dump[600], log[600], dump2[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
    snprintf(dump2, sizeof dump2, "%s/dump2.txt", t.dir.c_str());
    snprintf(log, sizeof log, "%s/log.jsonl", t.dir.c_str());
    const char* berg = R"({
  "types": { "sheet": { "runtime": false }, "frames": { "runtime": false } },
  "converters": {
    "cut":  { "from": "sheet",  "to": "frames",  "shell": "tools/cut",  "outputs": ["{stem}.frames"] },
    "pack": { "from": "frames", "to": "texture", "shell": "tools/pack", "args": "{in} {work} {tint}", "outputs": ["{stem}.png"] }
  },
  "rules": [
    { "match": "*.sheet",  "meta": { "type": "sheet" } },
    { "match": "*.frames", "meta": { "tint": "red" } }
  ]
})";
    t.put("assets/goldberg.berg", berg);
    t.put("assets/tools/cut.sh", "tr a-z A-Z < \"$1\" > \"$2/$GOLDBERG_STEM.frames\"\n");
    t.put("assets/tools/pack.sh", "{ echo \"packed $3 $GOLDBERG_META_TINT\"; cat \"$1\"; } > \"$2/$GOLDBERG_STEM.png\"\n");
    t.put("assets/ships/big.sheet", "big sheet\n");
    t.put("assets/a.png", "plain");
#define COOK(...) gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none" __VA_OPT__(,) __VA_ARGS__)

    // A chain of two cooks in order and lands only what the last one made, beside the source.
    KV_CHECK(c, COOK("--dump", dump, "--log", log) == 0);
    KV_CHECK(c, has(g_out.data, "goldberg: game: 4 files, 4 cooked, 0 clean, 0 failed"));
    KV_CHECK(c, strcmp(t.read("out/g/ships/big.png"), "packed red red\nBIG SHEET\n") == 0 && strcmp(t.read("out/g/a.png"), "plain") == 0);
    KV_CHECK(c, !io_is_file(t.path("out/g/ships/big.frames")) && !io_is_file(t.path("out/g/ships/big.sheet")) && !io_is_dir(t.path("out/g/tools")));
    const char* d = t.read("dump.txt");
    KV_CHECK(c, has(d, "file g:ships/big.sheet convert type=sheet path=cut>pack lands=no #") && has(d, "file g:tools/cut.sh ignore #"));
    KV_CHECK(c, has(d, "/big.frames convert type=frames path=pack lands=no tint=\"red\" #") && has(d, "/big.png copy type=texture path=copy lands=yes out=g/ships/big.png #"));
    {
        const char* cut = strstr(d, "request run g:ships/big.sheet cut");
        const char* pack = cut ? strstr(cut, "big.frames pack") : nullptr;
        const char* land = pack ? strstr(pack, "-> g/ships/big.png") : nullptr;
        KV_CHECK(c, cut && pack && land && count(d, "request run ") == 2);
    }
    // The log replays to the same graph, with no script run.
    KV_CHECK(c, gb("replay", log, "--dump", dump2) == 0);
    {
        IoBytes a, b;
        KV_CHECK(c, io_read_file(dump, &a) && io_read_file(dump2, &b) && a.size == b.size && memcmp(a.data, b.data, a.size) == 0);
        a.free(); b.free();
    }
    // Nothing changed: nothing runs.
    KV_CHECK(c, COOK("--dump", dump) == 0 && has(g_out.data, "4 files, 0 cooked, 4 clean, 0 failed") && count(t.read("dump.txt"), "request run ") == 0);

    // The second script edited: its step runs again, the first does not.
    t.put("assets/tools/pack.sh", "{ echo \"PACKED $3\"; cat \"$1\"; } > \"$2/$GOLDBERG_STEM.png\"\n");
    KV_CHECK(c, COOK("--dump", dump) == 0);
    d = t.read("dump.txt");
    KV_CHECK(c, count(d, "request run ") == 1 && has(d, "big.frames pack") && strcmp(t.read("out/g/ships/big.png"), "PACKED red\nBIG SHEET\n") == 0);
    // The first script edited: both run, since what it makes changed.
    t.put("assets/tools/cut.sh", "tr a-z A-Z < \"$1\" | tr ' ' '_' > \"$2/$GOLDBERG_STEM.frames\"\n");
    KV_CHECK(c, COOK("--dump", dump) == 0 && count(t.read("dump.txt"), "request run ") == 2 && strcmp(t.read("out/g/ships/big.png"), "PACKED red\nBIG_SHEET\n") == 0);
    // Edited without changing what it makes: it runs, and nothing after it does.
    t.put("assets/tools/cut.sh", "# the same\ntr a-z A-Z < \"$1\" | tr ' ' '_' > \"$2/$GOLDBERG_STEM.frames\"\n");
    KV_CHECK(c, COOK("--dump", dump) == 0 && count(t.read("dump.txt"), "request run ") == 1 && has(g_out.data, "1 cooked, 3 clean"));
    // The source changes, and so does a parameter a rule gives the second step.
    t.put("assets/ships/big.sheet", "bigger\n");
    KV_CHECK(c, COOK() == 0 && strcmp(t.read("out/g/ships/big.png"), "PACKED red\nBIGGER\n") == 0);
    t.put("assets/ships/goldberg.berg", R"({ "rules": [ { "match": "*.frames", "meta": { "tint": "blue" } } ] })");
    KV_CHECK(c, COOK("--dump", dump) == 0 && count(t.read("dump.txt"), "request run ") == 1 && strcmp(t.read("out/g/ships/big.png"), "PACKED blue\nBIGGER\n") == 0);

    // A script that fails fails its step, with what it said; what was cooked before stays.
    t.put("assets/tools/pack.sh", "echo 'no ink left' >&2\nexit 3\n");
    KV_CHECK(c, COOK() == 1);
    KV_CHECK(c, has(g_err.data, "big.frames: the converter \"pack\" failed (exit 3): no ink left") && strcmp(t.read("out/g/ships/big.png"), "PACKED blue\nBIGGER\n") == 0);
    // A declared output it did not write is a failure that names it; one it wrote and did
    // not declare is taken in, with a line.
    t.put("assets/tools/pack.sh", "echo x > \"$2/other.png\"\n");
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "the converter \"pack\" did not write \"big.png\", which it declares"));
    t.put("assets/tools/pack.sh", "echo x > \"$2/$GOLDBERG_STEM.png\"\necho y > \"$2/extra.png\"\n");
    KV_CHECK(c, COOK() == 0 && has(g_out.data, "the converter \"pack\" wrote extra.png, which it does not declare"));
    KV_CHECK(c, strcmp(t.read("out/g/ships/extra.png"), "y\n") == 0 && strcmp(t.read("out/g/ships/big.png"), "x\n") == 0);
    // It stops writing the extra: that output leaves (for the attic), the other stays.
    t.put("assets/tools/pack.sh", "echo x > \"$2/$GOLDBERG_STEM.png\"\n");
    KV_CHECK(c, COOK() == 0 && !io_is_file(t.path("out/g/ships/extra.png")) && io_is_file(t.path("out/g/ships/big.png")) && has(g_out.data, "moved g/ships/extra.png to the attic"));
    // No script, and a name the command line cannot fill in: each says which.
    KV_CHECK(c, io_remove(t.path("assets/tools/pack.sh")));
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "the converter \"pack\" runs tools/pack.sh, which is not there"));
    t.put("assets/tools/pack.sh", "echo x > \"$2/$GOLDBERG_STEM.png\"\n");
    t.put("assets/ships/goldberg.berg", R"({ "rules": [ { "match": "*.frames", "meta": { "tint": null } } ] })");
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "in \"args\", {tint} is not {in}, {work}, {name}, {stem} or a key of the asset's metadata"));
    t.put("assets/ships/goldberg.berg", R"({ "rules": [ { "match": "*.frames", "meta": { "tint": "blue" } } ] })");
    KV_CHECK(c, COOK() == 0);
    // The source goes: so does everything made from it, down to the output tree.
    KV_CHECK(c, io_remove(t.path("assets/ships/big.sheet")));
    KV_CHECK(c, COOK("--dump", dump) == 0 && !io_is_file(t.path("out/g/ships/big.png")) && io_is_file(t.path("out/g/a.png")));
    KV_CHECK(c, !has(t.read("dump.txt"), "(work)") || !has(t.read("dump.txt"), "file (work)"));
    KV_CHECK(c, COOK("--dump", dump) == 0 && !has(t.read("dump.txt"), "file (work)") && has(g_out.data, "0 cooked"));

    // The streaming converter: it makes a file, sleeps, writes it, sleeps, writes another,
    // sleeps, and ends. Each file is taken once it has been quiet, what follows it is
    // cooked while the script still runs, and the cook does not end before the script.
    // Quiet is a second: the gap between making one.tmj and writing it is a `sleep` and an
    // `echo`, each a process, and on a loaded Windows machine starting one can take longer
    // than a short settle, which then takes the file empty and again when written.
    t.put("assets/goldberg.berg", R"({
  "types": { "level": { "runtime": false } },
  "converters": { "hum": { "from": "level", "to": "map", "shell": "tools/hum", "outputs": "scan", "settle": 1.0 } },
  "rules": [ { "match": "*.level", "meta": { "type": "level" } } ]
})");
    io_remove(t.path("assets/ships/goldberg.berg"));
    t.put("assets/tools/hum.sh", ": > \"$2/one.tmj\"\nsleep 0.1\necho first >> \"$2/one.tmj\"\nsleep 2.4\necho second > \"$2/two.tmj\"\nsleep 0.4\n");
    t.put("assets/world.level", "a level");
    for (int pass = 0; pass < 2; ++pass) {
        const char* watch = pass ? "poll" : "auto";
        if (pass) { KV_CHECK(c, gb("clean", "--out", out) == 0); }
        f64 t0 = time_now();
        KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", watch, "--dump", dump, "--log", log) == 0);
        f64 took = time_now() - t0;
        KV_CHECK(c, took >= 2.85 && strcmp(t.read("out/g/one.tmj"), "first\n") == 0 && strcmp(t.read("out/g/two.tmj"), "second\n") == 0);
        d = t.read("dump.txt");
        bool once = has(d, "/one.tmj copy type=map path=copy lands=yes out=g/one.tmj #") && count(d, "/one.tmj -> g/one.tmj") == 1;
        KV_CHECK(c, once);
        if (!once) KV_ERROR("test", "streaming, %s: the dump:\n%s", watch, d);
        const char* l = t.read("log.jsonl");
        const char* one = nullptr;
        for (const char* p = l; (p = strstr(p, "\"kind\": \"cook-done\"")); ++p) {
            const char* end = strchr(p, '\n');
            const char* hit = strstr(p, "g/one.tmj");
            if (hit && end && hit < end) { one = p; break; }
        }
        const char* exited = strstr(l, "\"kind\": \"step-exit\"");
        KV_CHECK(c, one && exited && one < exited);
    }
    // Run again with nothing changed: the script does not run.
    KV_CHECK(c, COOK("--dump", dump) == 0 && count(t.read("dump.txt"), "request run ") == 0);
    // It fails after delivering: what it delivered is taken back, with what was cooked from it.
    t.put("assets/tools/hum.sh", "echo early > \"$2/one.tmj\"\nsleep 0.6\necho 'the hum stopped' >&2\nexit 1\n");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out) == 1);
    KV_CHECK(c, has(g_err.data, "the converter \"hum\" failed (exit 1): the hum stopped") && !io_is_file(t.path("out/g/one.tmj")) && !io_is_file(t.path("out/g/two.tmj")));
#undef COOK
    t.free();
}

// goldberg learn: the converter run once, what it wrote turned into a declaration, and
// that written into the .berg file with the rest of the file untouched.
// A path for a JSON document: a Windows path's backslashes doubled.
void json_path(const char* s, char* out, usize cap) {
    usize n = 0;
    for (; *s && n + 2 < cap; ++s) {
        if (*s == '\\' || *s == '"') out[n++] = '\\';
        out[n++] = *s;
    }
    out[n] = 0;
}

// "exec": a program run as it is, with no shell between. By an absolute path (this test
// executable, as a converter: `--upper IN OUT`); then as a program under the asset root,
// which is an input as a script is (a new build of it runs its steps again) and does not
// land. And the mistakes.
void test_exec(TestCtx& c) {
    c.begin("goldberg exec");
    if (!process_supported()) return;
#if defined(_WIN32)
    const char* ext = ".exe";
#else
    const char* ext = "";
#endif
    char self_json[1600];
    LocalPath self;
    KV_CHECK(c, platform_exe_dir(self));
    self.appendf("goldberg_tests%s", ext);
    json_path(self.c_str(), self_json, sizeof self_json);
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-exec"));
    char root[600], out[600], dump[600], berg[3200];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
#define COOK(...) gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none" __VA_OPT__(,) __VA_ARGS__)

    // By an absolute path: it cooks, and a second cook runs nothing.
    snprintf(berg, sizeof berg, R"({
  "types": { "low": { "runtime": false } },
  "converters": { "up": { "from": "low", "to": "text", "exec": "%s", "args": "--upper {in} {work}/{stem}.txt", "outputs": ["{stem}.txt"] } },
  "rules": [ { "match": "*.low", "meta": { "type": "low" } } ]
})", self_json);
    t.put("assets/goldberg.berg", berg);
    t.put("assets/a.low", "quiet words\n");
    KV_CHECK(c, COOK() == 0 && strcmp(t.read("out/g/a.txt"), "QUIET WORDS\n") == 0);
    KV_CHECK(c, COOK("--dump", dump) == 0 && !has(t.read("dump.txt"), "request run"));

    // Under the asset root: found beside the .berg file (up.exe first on Windows), kept out
    // of the output tree (by convention for .exe, by a rule where a program has no
    // extension), and an input: a different build of it runs the step again.
    char prog[900];
    snprintf(prog, sizeof prog, "%s/assets/tools/up%s", t.dir.c_str(), ext);
    io_make_dirs(t.path("assets/tools"));
    KV_CHECK(c, io_copy_file(self.c_str(), prog));
#if !defined(_WIN32)
    chmod(prog, 0755);
#endif
    t.put("assets/goldberg.berg", R"({
  "types": { "low": { "runtime": false } },
  "converters": { "up": { "from": "low", "to": "text", "exec": "tools/up", "args": "--upper {in} {work}/{stem}.txt", "outputs": ["{stem}.txt"] } },
  "rules": [ { "match": "*.low", "meta": { "type": "low" } }, { "match": "tools/up", "meta": { "cook": false } } ]
})");
    KV_CHECK(c, COOK("--dump", dump) == 0 && has(t.read("dump.txt"), "request run g:a.low up") && strcmp(t.read("out/g/a.txt"), "QUIET WORDS\n") == 0);
    KV_CHECK(c, !io_is_dir(t.path("out/g/tools")));
    KV_CHECK(c, COOK("--dump", dump) == 0 && !has(t.read("dump.txt"), "request run"));
    // Bytes past the end: it still runs. On Windows the program that just ran (or the virus
    // scanner, looking at a new .exe) can hold it a moment after it exits, longer under
    // load: the append is tried again until it lands, not skipped.
    bool appended = false;
    for (f64 until = time_now() + 10.0; !appended && time_now() < until;) {
        if (FILE* f = fopen(prog, "ab")) { appended = fputs("a new build", f) >= 0; fclose(f); }
        else time_sleep(0.05);
    }
    KV_CHECK(c, appended);
    KV_CHECK(c, COOK("--dump", dump) == 0 && has(t.read("dump.txt"), "request run g:a.low up"));

    // Both "shell" and "exec", or a program that is not there: said, and nothing cooked.
    t.put("assets/goldberg.berg", R"({ "types": { "low": { "runtime": false } },
  "converters": { "up": { "from": "low", "to": "text", "shell": "tools/up", "exec": "tools/up" } },
  "rules": [ { "match": "*.low", "meta": { "type": "low" } } ] })");
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "needs one of \"shell\" (the script it runs, without its extension), \"exec\" (the program it runs) or \"builtin\""));
    t.put("assets/goldberg.berg", R"({ "types": { "low": { "runtime": false } },
  "converters": { "up": { "from": "low", "to": "text", "exec": "tools/nope" } },
  "rules": [ { "match": "*.low", "meta": { "type": "low" } } ] })");
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "runs tools/nope") && has(g_err.data, "which is not there"));
#undef COOK
    t.free();
}

// The built-in kim converter: a .kim cooks to a .kimb by convention, in process, with the
// asset path recorded; a mistake fails the cook with its file and line.
void test_kim(TestCtx& c) {
    c.begin("goldberg kim");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-kim"));
    char root[600], out[600], dump[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
#define COOK(...) gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none" __VA_OPT__(,) __VA_ARGS__)
    const char* form = "use \"krome/std\"\nscreen form {\n  col gap=8 { button \"Save\" -> save }\n}\n";
    t.put("assets/ui/form.kim", form);
    t.put("assets/ui/form.lua", "return {}\n");
    KV_CHECK(c, COOK("--dump", dump) == 0 && has(t.read("dump.txt"), "request run g:ui/form.kim kim"));
    KV_CHECK(c, io_is_file(t.path("out/g/ui/form.kimb")) && !io_is_file(t.path("out/g/ui/form.kim")) && io_is_file(t.path("out/g/ui/form.lua")));
    Array<u8> want{};
    KimErrors e;
    KV_CHECK(c, kim_compile(form, strlen(form), "g/ui/form.kim", want, e));
    IoBytes got;
    KV_CHECK(c, io_read_file(t.path("out/g/ui/form.kimb"), &got) && got.size == want.len && memcmp(got.data, want.data, want.len) == 0);
    got.free();
    want.free();
    KV_CHECK(c, COOK("--dump", dump) == 0 && !has(t.read("dump.txt"), "request run"));

    t.put("assets/ui/bad.kim", "screen s {\n  box bg=#12\n}\n");
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "the converter \"kim\" failed") && has(g_err.data, "g/ui/bad.kim:2:10: a color is #rrggbb or #rrggbbaa"));
    KV_CHECK(c, !io_is_file(t.path("out/g/ui/bad.kimb")));

    // Checked against its preludes where their root is in the cook: a misspelled style
    // fails it, with the line; a prelude whose root is not here is not checked against.
    t.put("assets/ui/bad.kim", "screen s { box }\n");
    t.put("std/std.kim", "style card { bg=#202430 }\n");
    t.put("assets/ui/styled.kim", "use \"krome/std\"\nscreen s {\n  box [crad]\n}\n");
    char std_root[700];
    snprintf(std_root, sizeof std_root, "krome=%s/std", t.dir.c_str());
    KV_CHECK(c, gb("cook", "game", "--root", root, "--root", std_root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 1);
    KV_CHECK(c, has(g_err.data, "g/ui/styled.kim:3: no style 'crad'") && io_is_file(t.path("out/krome/std.kimb")));
    t.put("assets/ui/styled.kim", "use \"krome/std\"\nscreen s {\n  box [card]\n}\n");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--root", std_root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && io_is_file(t.path("out/g/ui/styled.kimb")));
    t.put("assets/ui/styled.kim", "use \"krome/std\"\nscreen s {\n  box [crad]\n}\n");
    KV_CHECK(c, COOK() == 0); // without krome's root: compiled, not checked
    t.put("assets/ui/styled.kim", "screen s { box }\n");

    // A built-in converter is goldberg's: a name it does not have, or args, are refused.
    t.put("assets/goldberg.berg", R"({ "types": { "low": { "runtime": false } },
  "converters": { "up": { "from": "low", "to": "text", "builtin": "nope" } } })");
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "\"builtin\" names one goldberg has (blend, efk, gltf, kim, ktex, level, level3, svg)"));
#undef COOK
    t.free();
}

// The model the collider cook is tested on, as tests/colliders/make_colliders.py made it.
const char k_colliders_gltf[] =
#include "colliders/colliders_gltf.inc"
    ;

// Colliders by convention (3D slice 3): each way a node can say it is one, into the .mok's
// collider records, in the space of the node each belongs to; the nodes that are colliders
// not drawn, and a mesh only they use not cooked to draw; names from the rule's metadata;
// and the mistakes, each named by its node.
void test_colliders(TestCtx& c) {
    c.begin("goldberg colliders");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-colliders"));
    char root[600], out[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
#define COOK() gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none")
    const char* rules = R"({ "rules": [ { "match": "*.gltf", "meta": { "layers": "ground=1, wall=2, prop=4", "surfaces": "stone=10, wood=11" } } ] })";
    t.put("assets/goldberg.berg", rules);
    t.put("assets/level/colliders.gltf", k_colliders_gltf);
    KV_CHECK(c, COOK() == 0);
    IoBytes file;
    KV_CHECK(c, io_read_file(t.path("out/g/level/colliders.mok"), &file));
    u8* bytes = (u8*)alloc_in(mem_general(), file.size + 16, 16);
    KV_TEST_HAVE(bytes);
    memcpy(bytes, file.data, file.size);
    MokView v;
    const char* why = "";
    KV_CHECK(c, mok_read(bytes, file.size, &v, &why));
    auto p3 = [](const f32* f) { return point3{f[0], f[1], f[2]}; };
    KV_CHECK(c, v.nodes.len == 12 && v.colliders.len == 7);
    if (v.colliders.len == 7 && v.nodes.len == 12) {
        // Drawn: the floor (it is "visual"), the crate, the pillar, the ball, the wall, the ramp.
        // Not: every collider node. The meshes only colliders use have nothing to draw.
        const bool drawn[12] = {true, true, false, true, false, true, false, true, false, true, false, false};
        bool as_said = true;
        for (u32 i = 0; i < 12; ++i) as_said = as_said && (v.nodes[i].mesh != kMokNone) == drawn[i];
        KV_CHECK(c, as_said);
        KV_CHECK(c, v.meshes.len == 8 && v.meshes[1].primitive_count == 1 && v.meshes[6].primitive_count == 0 && v.meshes[7].primitive_count == 0);
        // The floor: its own triangles, in its own space, by the names the rule gives.
        const MokCollider& floor = v.colliders[0];
        KV_CHECK(c, floor.node == 0 && floor.shape == (u32)MokColliderShape::Mesh && floor.point_count == 4 && floor.index_count == 6 && floor.layer == 1 && floor.surface == 10);
        KV_CHECK(c, !strcmp(v.str(floor.name), "floor"));
        // The crate: `crate_col` with nothing said is the hull of its vertices, the crate's.
        const MokCollider& crate = v.colliders[1];
        KV_CHECK(c, crate.node == 1 && crate.shape == (u32)MokColliderShape::Hull && crate.point_count == 8 && crate.plane_count == 6 && crate.edge_count == 12 && crate.layer == 1 && crate.surface == 0);
        hull3 h = v.hull(crate);
        f32 at = 0.0f;
        KV_CHECK(c, ray3_hull(ray3{point3{0, 3, 0}, vec3{0, -1, 0}}, h, &at) && nearly(at, 2.5f)); // in the crate's space: its top at 0.5
        // The pillar: a capsule along its longest side, as thick as the wider of the others.
        const MokCollider& pillar = v.colliders[2];
        KV_CHECK(c, pillar.node == 3 && pillar.shape == (u32)MokColliderShape::Capsule && pillar.layer == 2 && nearly(pillar.radius, 0.3f));
        KV_CHECK(c, nearly(p3(pillar.a), point3{0, -1.2f, 0}) && nearly(p3(pillar.b), point3{0, 1.2f, 0}));
        // The ball: `ball_col.001`, a sphere fitted to its bounds, its node's scale in it.
        const MokCollider& ball = v.colliders[3];
        KV_CHECK(c, ball.node == 5 && ball.shape == (u32)MokColliderShape::Sphere && ball.layer == 4 && ball.surface == 11 && nearly(ball.radius, 1.0f) && nearly(p3(ball.a), point3{0, 0, 0}));
        // The wall: a box where its collider node is under it, two layers by name, a surface by number.
        const MokCollider& wall = v.colliders[4];
        KV_CHECK(c, wall.node == 7 && wall.shape == (u32)MokColliderShape::Box && wall.layer == 3 && wall.surface == 3);
        KV_CHECK(c, nearly(p3(wall.a), point3{0, 0, 0.5f}) && nearly(vec3{wall.half[0], wall.half[1], wall.half[2]}, vec3{2, 1, 0.1f}) && nearly(wall.rotation[3], 1.0f));
        // The ramp: its triangles, a layer by number.
        const MokCollider& ramp = v.colliders[5];
        KV_CHECK(c, ramp.node == 9 && ramp.shape == (u32)MokColliderShape::Mesh && ramp.point_count == 6 && ramp.index_count == 24 && ramp.layer == 2);
        // The hull around it all: no node's, its own scale in its points.
        const MokCollider& bounds = v.colliders[6];
        KV_CHECK(c, bounds.node == kMokNone && bounds.shape == (u32)MokColliderShape::Hull && bounds.point_count == 8);
        aabb3 box = aabb3_empty();
        for (u32 i = 0; i < bounds.point_count; ++i) box = aabb3_grow(box, v.collider_points[bounds.first_point + i]);
        KV_CHECK(c, nearly(box.min, point3{-2.5f, -1.5f, -2.5f}) && nearly(box.max, point3{2.5f, 1.5f, 2.5f}));
    }
    free_in(mem_general(), bytes, file.size + 16);
    file.free();

    // The mistakes: a layer the rules do not name; a shape that is not one; a hull of a flat mesh.
    auto with = [&](const char* from, const char* to) {
        static Array<char> text;
        text.len = 0;
        const char* at = strstr(k_colliders_gltf, from);
        if (!at) return "";
        usize head = (usize)(at - k_colliders_gltf);
        memcpy(text.push_n(head), k_colliders_gltf, head);
        memcpy(text.push_n(strlen(to)), to, strlen(to));
        const char* rest = at + strlen(from);
        memcpy(text.push_n(strlen(rest) + 1), rest, strlen(rest) + 1);
        return (const char*)text.data;
    };
    t.put("assets/level/colliders.gltf", with("\"layer\":\"prop\"", "\"layer\":\"porp\""));
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "node 'ball_col.001': its layer 'porp' is not a name the rules give"));
    t.put("assets/level/colliders.gltf", with("\"collider\":\"capsule\"", "\"collider\":\"blob\""));
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "node 'pillar_shape': collider = 'blob' is not hull, mesh, box, sphere, capsule or visual"));
    t.put("assets/level/colliders.gltf", with("{\"name\":\"crate_col\",\"mesh\":1}", "{\"name\":\"crate_col\",\"mesh\":0}"));
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "node 'crate_col': its points make no hull"));
    // collider = false: a node named like one is an ordinary node again.
    t.put("assets/level/colliders.gltf", with("{\"name\":\"crate_col\",\"mesh\":1}", "{\"name\":\"crate_col\",\"mesh\":1,\"extras\":{\"collider\":false}}"));
    KV_CHECK(c, COOK() == 0);
#undef COOK
    t.free();
}

// The model the skin and clip cook is tested on, as tests/skin/make_rig_gltf.py made it.
const char k_rig_gltf[] =
#include "skin/rig_gltf.inc"
    ;

// Skins and clips (3D slice 4): the rig's skin, its joints and inverse binds; its tube's
// joints and weights as the cook keeps them (the heaviest four, ties to the lower joint,
// bytes that sum to 255); its clips, a rotation's last key brought to the hemisphere of the
// one before, a step track, and a cubic track left out; the node drawn by the
// skin naming it. Two cooks give the same bytes.
void test_skins(TestCtx& c) {
    c.begin("goldberg skins and clips");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-skins"));
    char root[600], out[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
#define COOK() gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none")
    t.put("assets/rig.gltf", k_rig_gltf);
    KV_CHECK(c, COOK() == 0); // (what the cook says of the fifth weight and the cubic track: a step that passes prints nothing)
    IoBytes file;
    KV_CHECK(c, io_read_file(t.path("out/g/rig.mok"), &file));
    u8* bytes = (u8*)alloc_in(mem_general(), file.size + 16, 16);
    KV_TEST_HAVE(bytes);
    memcpy(bytes, file.data, file.size);
    MokView v;
    const char* why = "";
    KV_CHECK(c, mok_read(bytes, file.size, &v, &why));
    KV_CHECK(c, v.nodes.len == 6 && v.skins.len == 1 && v.primitives.len == 1 && v.clips.len == 2);
    if (v.nodes.len == 6 && v.skins.len == 1 && v.primitives.len == 1 && v.clips.len == 2) {
        // The skin: five joints, the nodes 1 to 5, each with the inverse of its place.
        const MokSkin& sk = v.skins[0];
        KV_CHECK(c, !strcmp(v.str(sk.name), "rig") && sk.joint_count == 5 && sk.skeleton == 1);
        bool joints = true;
        const f32 down[5] = {0, -1, -2, -2, -2};
        for (u32 j = 0; j < 5; ++j) joints = joints && v.skin_joints[sk.first_joint + j] == j + 1 && nearly(v.inverse_binds[sk.first_joint + j].t, vec3{0, down[j], 0});
        KV_CHECK(c, joints);
        KV_CHECK(c, v.nodes[0].skin == 0 && v.nodes[0].mesh == 0 && v.nodes[1].skin == kMokNone);
        // The tube's stream: every vertex's weights by its ring (its height, from its position).
        const MokPrimitive& pr = v.primitives[0];
        KV_CHECK(c, (pr.flags & kMokHasSkin) && pr.vertex_count >= 12);
        bool rings = true;
        for (u32 i = 0; i < pr.vertex_count; ++i) {
            const MokVertex& mv = v.vertices[(u32)pr.first_vertex + i];
            const MokSkinVertex& sv = v.skin_vertices[pr.first_skin_vertex + i];
            u32 ring = mv.pos[1] < 16384 ? 0 : mv.pos[1] < 49152 ? 1 : 2;
            if (ring == 0) rings = rings && sv.joints[0] == 0 && sv.weights[0] == 255;
            // mid 0.5, then base and tip at 0.25 each: 128, 64, 64 is 256, so mid gives one back.
            if (ring == 1) rings = rings && sv.joints[0] == 1 && sv.joints[1] == 0 && sv.joints[2] == 2 && sv.weights[0] == 127 && sv.weights[1] == 64 && sv.weights[2] == 64 && sv.weights[3] == 0;
            // tip, mid, base, x1 of five (x2's 0.05 dropped), over 0.95: 134, 54, 40, 27.
            if (ring == 2) rings = rings && sv.joints[0] == 2 && sv.joints[1] == 1 && sv.joints[2] == 0 && sv.joints[3] == 3 && sv.weights[0] == 134 && sv.weights[1] == 54 && sv.weights[2] == 40 && sv.weights[3] == 27;
        }
        KV_CHECK(c, rings);
        // The clips: bend's three rotation keys on mid, the last turned to the first's side.
        const MokClip& bend = v.clips[0];
        KV_CHECK(c, !strcmp(v.str(bend.name), "bend") && bend.track_count == 1 && nearly(bend.duration, 1.0f));
        const MokTrack& turn = v.tracks[bend.first_track];
        KV_CHECK(c, turn.node == 2 && !strcmp(v.str(turn.node_name), "mid") && turn.channel == (u32)MokChannel::Rotation && turn.interp == (u32)MokInterp::Linear && turn.key_count == 3);
        const f32* q = &v.key_values[turn.first_value];
        KV_CHECK(c, nearly(q[8 + 2], 0.70710678f) && nearly(q[8 + 3], 0.70710678f) && nearly(v.key_times[turn.first_key + 1], 0.5f));
        // rise: base stepped up; the cubic track on tip left out.
        const MokClip& rise = v.clips[1];
        KV_CHECK(c, !strcmp(v.str(rise.name), "rise") && rise.track_count == 1 && nearly(rise.duration, 0.25f));
        const MokTrack& up = v.tracks[rise.first_track];
        KV_CHECK(c, up.node == 1 && up.channel == (u32)MokChannel::Translation && up.interp == (u32)MokInterp::Step && nearly(v.key_values[up.first_value + 4], 0.5f));
    }
    free_in(mem_general(), bytes, file.size + 16);
    // The same bytes from a cook from nothing.
    char again[600];
    snprintf(again, sizeof again, "%s/again", t.dir.c_str());
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", again, "--watch", "none", "--state", t.path("state2.json")) == 0);
    IoBytes second;
    KV_CHECK(c, io_read_file(t.path("again/g/rig.mok"), &second) && second.size == file.size && !memcmp(second.data, file.data, file.size));
    second.free();
    file.free();
#undef COOK
    t.free();
}

// A glTF scene as a level (3D slice 3): the same model, typed `level3.scene` by a rule, with its
// ball made an entity and its pillar's collider a box, cooks to a .lok beside its .mok:
// the drawn nodes as pieces where the scene has them, the colliders baked into the static
// block in the world, the entity with its properties, the scene's own, the agent from the
// rule; a second cook runs no step; and a sphere in a level's static world is refused.
void test_level(TestCtx& c) {
    c.begin("goldberg level");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-level"));
    char root[600], out[600], dump[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
#define COOK() gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none", "--dump", dump)
    t.put("assets/goldberg.berg", R"({ "rules": [ { "match": "level/*.gltf", "meta": { "type": "level3.scene", "layers": "ground=1, wall=2, prop=4", "surfaces": "stone=10, wood=11", "agent_radius": 0.4, "agent_slope": 30 } } ] })");
    // The text with each `from` replaced by its `to`, in turn.
    auto edit = [&](std::initializer_list<const char*> pairs) {
        static Array<char> text, next;
        text.len = 0;
        memcpy(text.push_n(sizeof k_colliders_gltf), k_colliders_gltf, sizeof k_colliders_gltf);
        for (const char* const* p = pairs.begin(); p + 1 < pairs.end(); p += 2) {
            const char* at = strstr(text.data, p[0]);
            if (!at) return "";
            next.len = 0;
            usize head = (usize)(at - text.data);
            memcpy(next.push_n(head), text.data, head);
            memcpy(next.push_n(strlen(p[1])), p[1], strlen(p[1]));
            const char* rest = at + strlen(p[0]);
            memcpy(next.push_n(strlen(rest) + 1), rest, strlen(rest) + 1);
            Array<char> swap = text; text = next; next = swap;
        }
        return (const char*)text.data;
    };
    const char* ball_was = "{\"name\":\"ball\",\"mesh\":3,\"translation\":[-2,0.5,0],\"children\":[6]}";
    const char* ball_is = "{\"name\":\"ball\",\"mesh\":3,\"translation\":[-2,0.5,0],\"children\":[6],\"extras\":{\"class\":\"pickup\",\"value\":5,\"weight\":1.5,\"shiny\":true,\"tint\":\"#ff8000\",\"note\":{\"a\":1}}}";
    const char* scene_was = "\"scenes\":[{\"nodes\":[0,1,3,5,7,9,11]}]";
    const char* scene_is = "\"scenes\":[{\"nodes\":[0,1,3,5,7,9,11],\"extras\":{\"music\":\"crypt\"}}]";
    t.put("assets/level/cellar.gltf", edit({ball_was, ball_is, "\"collider\":\"capsule\"", "\"collider\":\"box\"", scene_was, scene_is}));
    KV_CHECK(c, COOK() == 0); // (the nested `note` is said by the converter and left out; a step that passes prints nothing)
    KV_CHECK(c, io_is_file(t.path("out/g/level/cellar.mok")));
    IoBytes file;
    KV_CHECK(c, io_read_file(t.path("out/g/level/cellar.lok"), &file));
    u8* bytes = (u8*)alloc_in(mem_general(), file.size + 16, 16);
    KV_TEST_HAVE(bytes);
    memcpy(bytes, file.data, file.size);
    LokView v;
    const char* why = "";
    KV_CHECK(c, lok_read(bytes, file.size, &v, &why));
    if (v.models.len) {
        KV_CHECK(c, v.models.len == 1 && !strcmp(v.str(v.models[0]), "g/level/cellar.mok"));
        // The pieces: the floor, the crate, the pillar, the wall, the ramp, each where the scene
        // has it. Not the ball, which is the game's, nor any collider.
        KV_CHECK(c, v.pieces.len == 5 && v.pieces[0].node == 0 && v.pieces[1].node == 1 && v.pieces[2].node == 3 && v.pieces[3].node == 7 && v.pieces[4].node == 9);
        KV_CHECK(c, v.pieces[1].translation[1] == 0.5f && v.pieces[3].translation[2] == -3.0f && nearly(v.pieces[3].rotation[1], 0.70710678f, 1e-5f) && v.pieces[2].scale[0] == 1.0f);
        // The static world, in the world: the floor's two triangles and the ramp's eight; the
        // crate's hull, the pillar's box, the wall's box and the hull around it all.
        KV_CHECK(c, v.statics.triangles.len == 10 && v.statics.hulls.len == 4);
        Static3Hit hit;
        // Down beside the crate, inside the big hull's top (y = 1.5): that hull first.
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{0, 3, 0}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit) && nearly(hit.t, 1.5f, 1e-4f));
        // Along z = -3, outside it: the wall's box, turned a quarter with its wall and half a
        // meter off it, on two layers by name and a surface by number.
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{-3, 1, -3}, vec3{1, 0, 0}}, 10.0f, 2, &hit) && nearly(hit.t, 3.4f, 1e-4f) && hit.surface == 3 && hit.layer == 3);
        // The pillar's box, as wide as the pillar: from the side at its middle height.
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{2, 2.9f, 5}, vec3{0, 0, -1}}, 10.0f, 2, &hit) && nearly(hit.t, 4.7f, 1e-4f));
        // The entity: the ball, its class, where it is, its mesh's bounds as its size, and its
        // properties each as its type.
        KV_CHECK(c, v.entities.len == 1 && !strcmp(v.str(v.entities[0].name), "ball") && !strcmp(v.str(v.entities[0].cls), "pickup"));
        if (v.entities.len == 1) {
            const LokEntity& e = v.entities[0];
            KV_CHECK(c, e.translation[0] == -2.0f && e.translation[1] == 0.5f && e.size[0] == 1.0f && e.size[2] == 1.0f);
            Span<const LokProp> props = v.props_of(e);
            KV_CHECK(c, props.len == 4 && lok_int(lok_prop(v, props, "value")) == 5 && lok_float(lok_prop(v, props, "weight")) == 1.5f);
            KV_CHECK(c, lok_bool(lok_prop(v, props, "shiny")) && lok_color(lok_prop(v, props, "tint")) == 0xFFFF8000u && !lok_prop(v, props, "class"));
        }
        KV_CHECK(c, v.level_props.len == 1 && !strcmp(lok_string(v, lok_prop(v, v.level_props, "music")), "crypt"));
        KV_CHECK(c, v.agent.radius == 0.4f && nearly(v.agent.slope_limit, 30.0f * 3.14159265f / 180.0f, 1e-5f) && v.agent.height == 1.8f);
    }
    free_in(mem_general(), bytes, file.size + 16);
    file.free();
    // Nothing changed: no step runs.
    KV_CHECK(c, COOK() == 0 && !has(t.read("dump.txt"), "request run"));
    // As it was, its pillar a capsule and its ball a sphere of no class: refused, each by name.
    t.put("assets/level/cellar.gltf", k_colliders_gltf);
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "node 'pillar_shape': a sphere or a capsule collider is for a body") && has(g_err.data, "node 'ball_col.001': a sphere or a capsule"));
#undef COOK
    t.free();
}

// A Tiled map and a kit (3D slice 3): the collider model as a kit, a tileset written here
// with a tile a piece, and a map of two tile layers and an object layer cook to a .lok: the
// pieces at their cells' centers, turned by Tiled's rotations, a floor up at its layer's
// `y`; the kit's colliders baked where the pieces are; a tile object placed freely; a
// rectangle and a point with classes as entities; a light; the map's properties. The kit
// saved cooks the map again. A mirrored tile and a round collider are refused by name.
void test_level3_map(TestCtx& c) {
    c.begin("goldberg level3");
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-level3"));
    char root[600], out[600], dump[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
#define COOK() gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none", "--dump", dump)
    t.put("assets/goldberg.berg", R"({ "meta": { "layers": "ground=1, wall=2, prop=4", "surfaces": "stone=10, wood=11" },
  "rules": [ { "match": "maps/*.tmj", "meta": { "type": "level3.map" } }, { "match": "*.tsj", "meta": { "cook": false } } ] })");
    t.put("assets/kit/colliders.gltf", k_colliders_gltf);
    auto tile = [](const char* id, const char* node) {
        static char buf[5][300];
        static u32 at = 0;
        char* b = buf[at++ % 5];
        snprintf(b, 300, R"({"id":%s,"properties":[{"name":"model","type":"string","value":"colliders.gltf"},{"name":"node","type":"string","value":"%s"}]})", id, node);
        return (const char*)b;
    };
    char tsj[2400];
    snprintf(tsj, sizeof tsj, R"({"type":"tileset","name":"kit","tilewidth":32,"tileheight":32,"tilecount":5,"columns":5,"margin":0,"spacing":0,
"image":"kit.png","imagewidth":160,"imageheight":32,"tiles":[%s,%s,%s,%s,%s]})", tile("0", "floor"), tile("1", "crate"), tile("2", "wall"), tile("3", "ramp"), tile("4", "ball"));
    t.put("assets/kit/kit.tsj", tsj);
    // 3 x 2 cells of 32 px, 4 m each. Ground: four floors and, at (2, 1), a crate turned a
    // quarter clockwise (Tiled's diagonal and horizontal bits). Upper, at y = 3: a crate at
    // (0, 0). Things: a wall as a tile object, a trigger, a spawn point, a light.
    const char* map_fmt = R"({"type":"map","orientation":"orthogonal","renderorder":"right-down","width":3,"height":2,"tilewidth":32,"tileheight":32,"infinite":false,
"properties":[{"name":"cell","type":"float","value":4},{"name":"music","type":"string","value":"crypt"}],
"tilesets":[{"firstgid":1,"source":"../kit/kit.tsj"}],
"layers":[
 {"type":"tilelayer","id":1,"name":"ground","width":3,"height":2,"visible":true,"opacity":1,"x":0,"y":0,"data":[1,1,1, 1,0,%s]},
 {"type":"tilelayer","id":2,"name":"upper","width":3,"height":2,"visible":true,"opacity":1,"x":0,"y":0,"data":[2,0,0, 0,0,0],
  "properties":[{"name":"y","type":"float","value":3}]},
 {"type":"objectgroup","id":3,"name":"things","visible":true,"opacity":1,"x":0,"y":0,"objects":[
  {"id":1,"name":"","type":"","gid":%s,"x":64,"y":96,"width":32,"height":32,"rotation":0,"visible":true},
  {"id":2,"name":"exit","type":"trigger","x":0,"y":0,"width":64,"height":32,"rotation":0,"visible":true,
   "properties":[{"name":"height","type":"float","value":3},{"name":"to","type":"string","value":"cellar"},{"name":"keys","type":"int","value":2}]},
  {"id":3,"name":"start","type":"spawn","point":true,"x":16,"y":48,"width":0,"height":0,"rotation":0,"visible":true},
  {"id":4,"name":"","type":"light","point":true,"x":48,"y":16,"width":0,"height":0,"rotation":0,"visible":true,
   "properties":[{"name":"color","type":"color","value":"#ffff8000"},{"name":"candela","type":"float","value":50},{"name":"y","type":"float","value":2.5}]}
 ]}]})";
    char map[4000];
    snprintf(map, sizeof map, map_fmt, "2684354562", "3"); // 0xA0000002: the crate, turned
    t.put("assets/maps/hall.tmj", map);
    KV_CHECK(c, COOK() == 0);
    IoBytes file;
    KV_CHECK(c, io_read_file(t.path("out/g/maps/hall.lok"), &file));
    u8* bytes = (u8*)alloc_in(mem_general(), file.size + 16, 16);
    KV_TEST_HAVE(bytes);
    memcpy(bytes, file.data, file.size);
    LokView v;
    const char* why = "";
    KV_CHECK(c, lok_read(bytes, file.size, &v, &why));
    if (v.models.len) {
        auto at = [](const f32* f) { return point3{f[0], f[1], f[2]}; };
        KV_CHECK(c, v.models.len == 1 && !strcmp(v.str(v.models[0]), "g/kit/colliders.mok")); // the kit's own cooked model
        // Four floors, the turned crate, the crate upstairs, the wall: by the layers' order.
        KV_CHECK(c, v.pieces.len == 7 && v.pieces[0].node == 0 && nearly(at(v.pieces[0].translation), point3{2, 0, 2}) && nearly(at(v.pieces[3].translation), point3{2, 0, 6}));
        KV_CHECK(c, v.pieces[4].node == 1 && nearly(at(v.pieces[4].translation), point3{10, 0, 6}));
        // A quarter clockwise from above is a quarter against +y's way: (0, -sin 45, 0, cos 45).
        KV_CHECK(c, nearly(v.pieces[4].rotation[1], -0.70710678f, 1e-5f) && nearly(v.pieces[4].rotation[3], 0.70710678f, 1e-5f));
        KV_CHECK(c, v.pieces[5].node == 1 && nearly(at(v.pieces[5].translation), point3{2, 3, 2}));
        KV_CHECK(c, v.pieces[6].node == 7 && nearly(at(v.pieces[6].translation), point3{10, 0, 10})); // the tile object: its middle, not its corner
        // The static world: each floor's two triangles; the crates' hulls and the wall's box.
        KV_CHECK(c, v.statics.triangles.len == 8 && v.statics.hulls.len == 3);
        Static3Hit hit;
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{10, 5, 6}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit) && nearly(hit.t, 4.5f, 1e-4f)); // the crate on the ground
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{2, 5, 2}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit) && nearly(hit.t, 1.5f, 1e-4f)); // the one upstairs
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{8, 0.5f, 10}, vec3{1, 0, 0}}, 10.0f, 2, &hit) && nearly(hit.t, 2.4f, 1e-4f) && hit.surface == 3); // the wall's box
        KV_CHECK(c, static3_ray(v.statics, ray3{point3{6, 5, 2}, vec3{0, -1, 0}}, 10.0f, 1, &hit) && nearly(hit.t, 5.0f, 1e-4f) && hit.surface == 10); // a floor, by name
        // The entities: the trigger a box as tall as its `height`, the spawn a point.
        KV_CHECK(c, v.entities.len == 2);
        if (v.entities.len == 2) {
            const LokEntity& exit = v.entities[0];
            KV_CHECK(c, !strcmp(v.str(exit.name), "exit") && !strcmp(v.str(exit.cls), "trigger") && nearly(at(exit.translation), point3{4, 1.5f, 2}) && nearly(at(exit.size), point3{8, 3, 4}));
            KV_CHECK(c, !strcmp(lok_string(v, lok_prop(v, v.props_of(exit), "to")), "cellar") && lok_int(lok_prop(v, v.props_of(exit), "keys")) == 2);
            const LokEntity& start = v.entities[1];
            KV_CHECK(c, !strcmp(v.str(start.name), "start") && !strcmp(v.str(start.cls), "spawn") && nearly(at(start.translation), point3{2, 0, 6}) && start.size[0] == 0.0f && start.prop_count == 0);
        }
        KV_CHECK(c, v.lights.len == 1 && nearly(at(v.lights[0].position), point3{6, 2.5f, 2}) && v.lights[0].candela == 50.0f && v.lights[0].color[0] == 1.0f && v.lights[0].color[2] == 0.0f);
        KV_CHECK(c, v.lights.len == 1 && v.lights[0].color[1] > 0.2f && v.lights[0].color[1] < 0.23f); // 128 of 255, in linear light
        KV_CHECK(c, v.level_props.len == 1 && !strcmp(lok_string(v, lok_prop(v, v.level_props, "music")), "crypt"));
    }
    free_in(mem_general(), bytes, file.size + 16);
    file.free();
    // Nothing changed: no step. The kit saved: the map's step again (and the kit's own).
    KV_CHECK(c, COOK() == 0 && !has(t.read("dump.txt"), "request run"));
    char kit_again[sizeof k_colliders_gltf + 2];
    snprintf(kit_again, sizeof kit_again, "%s ", k_colliders_gltf);
    t.put("assets/kit/colliders.gltf", kit_again);
    KV_CHECK(c, COOK() == 0 && has(t.read("dump.txt"), "request run g:maps/hall.tmj"));
    // A tile flipped so that it mirrors (the horizontal bit alone): refused, with the layer and the cell.
    snprintf(map, sizeof map, map_fmt, "2147483650", "3");
    t.put("assets/maps/hall.tmj", map);
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "layer 'ground', cell (2, 1): flipped so that it mirrors"));
    // The ball, whose collider is a sphere: no part of a static world, by kit and node.
    snprintf(map, sizeof map, map_fmt, "2", "5");
    t.put("assets/maps/hall.tmj", map);
    KV_CHECK(c, COOK() == 1 && has(g_err.data, "node 'ball_col.001': a sphere or a capsule collider is for a body"));
#undef COOK
    t.free();
}

void test_learn(TestCtx& c) {
    c.begin("goldberg learn");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-learn"));
    char root[600], out[600], sheet[600], level[600], png[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(sheet, sizeof sheet, "%s/assets/ships/big.sheet", t.dir.c_str());
    snprintf(level, sizeof level, "%s/assets/world.level", t.dir.c_str());
    snprintf(png, sizeof png, "%s/assets/a.png", t.dir.c_str());
    const char* berg = R"({
  // the module's rules, with a comment that must survive
  "types": { "sheet": { "runtime": false }, "level": {} },
  "converters": {
    "cut": {
      "from": "sheet",   // what it takes
      "to": "texture",
      "shell": "tools/cut"
    },
    "hum": { "from": "level", "to": "map", "shell": "tools/hum", "outputs": ["wrong.tmj"] }
  },
  "rules": [
    { "match": "*.sheet", "meta": { "type": "sheet" } },
    { "match": "*.level", "meta": { "type": "level" } }
  ]
})";
    t.put("assets/goldberg.berg", berg);
    t.put("assets/tools/cut.sh", "for i in 0 1 2; do echo \"frame $i\" > \"$2/${GOLDBERG_STEM}_$i.png\"; done\necho '{}' > \"$2/$GOLDBERG_STEM.atlas.json\"\n");
    t.put("assets/tools/hum.sh", "echo a > \"$2/one.tmj\"\nsleep 0.3\necho b >> \"$2/one.tmj\"\nsleep 0.7\necho c > \"$2/two.tmj\"\n");
    t.put("assets/ships/big.sheet", "sheet");
    t.put("assets/world.level", "level");
    t.put("assets/a.png", "png");

    // With no outputs declared a cook takes what the script writes, and says what to run.
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 1); // hum's declaration is wrong
    KV_CHECK(c, has(g_out.data, "the converter \"cut\" declares no outputs; it wrote 4 (big.atlas.json, big_0.png, big_1.png, big_2.png). `goldberg learn`"));
    KV_CHECK(c, has(g_err.data, "the converter \"hum\" did not write \"wrong.tmj\", which it declares"));

    // --dry-run says what it would write and writes nothing.
    KV_CHECK(c, gb("learn", sheet, "--root", root, "--dry-run") == 0);
    KV_CHECK(c, has(g_out.data, "\"cut\" on ships/big.sheet wrote 4 files") && has(g_out.data, "would write into") && strcmp(t.read("assets/goldberg.berg"), berg) == 0);
    KV_CHECK(c, has(g_out.data, "big.atlas.json   (by its name a data; as an output of \"cut\" it is a texture)"));
    // For real: one member added, on a line of its own like its neighbours; every other byte as it was.
    KV_CHECK(c, gb("learn", sheet, "--root", root) == 0);
    KV_CHECK(c, has(g_out.data, "converter \"cut\": \"outputs\": [\"{stem}.atlas.json\", \"{stem}_*.png\"] (it declared none)"));
    const char* b = t.read("assets/goldberg.berg");
    KV_CHECK(c, has(b, "      \"shell\": \"tools/cut\",\n      \"outputs\": [\"{stem}.atlas.json\", \"{stem}_*.png\"]\n    },"));
    KV_CHECK(c, has(b, "// the module's rules, with a comment that must survive") && has(b, "\"from\": \"sheet\",   // what it takes") && has(b, "\"outputs\": [\"wrong.tmj\"] }"));
    KV_CHECK(c, strlen(b) == strlen(berg) + strlen(",\n      \"outputs\": [\"{stem}.atlas.json\", \"{stem}_*.png\"]"));
    // Again: the declaration holds, and nothing is written.
    KV_CHECK(c, gb("learn", sheet, "--root", root) == 0 && has(g_out.data, "already declares this") && has(g_out.data, "Nothing was changed"));

    // A wrong declaration is replaced, in place, on its one line. The script takes a
    // second over two files, and learn says what that could mean.
    KV_CHECK(c, gb("learn", level, "--root", root) == 0);
    KV_CHECK(c, has(g_out.data, "converter \"hum\": \"outputs\": [\"one.tmj\", \"two.tmj\"] (it declared [\"wrong.tmj\"])") && has(g_out.data, "`goldberg learn --scan`"));
    KV_CHECK(c, has(t.read("assets/goldberg.berg"), "\"hum\": { \"from\": \"level\", \"to\": \"map\", \"shell\": \"tools/hum\", \"outputs\": [\"one.tmj\", \"two.tmj\"] }"));
    // The cook now has nothing to say about either.
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && !has(g_out.data, "declare") && io_is_file(t.path("out/g/ships/big_2.png")) && io_is_file(t.path("out/g/two.tmj")));
    // --scan declares it as a streaming converter, with a settle time from what was seen.
    KV_CHECK(c, gb("learn", level, "--root", root, "--scan") == 0 && has(g_out.data, "\"outputs\": \"scan\", \"settle\": "));
    b = t.read("assets/goldberg.berg");
    // Twice the longest pause seen in one file: the script's 0.3 s, or more when a loaded
    // machine stretched it.
    const char* hum = "\"shell\": \"tools/hum\", \"outputs\": \"scan\", \"settle\": ";
    const char* said = strstr(b, hum);
    f64 settle = said ? atof(said + strlen(hum)) : 0.0;
    KV_CHECK(c, settle >= 0.6 && settle < 30.0 && has(b, "\"outputs\": [\"{stem}.atlas.json\", \"{stem}_*.png\"]\n"));
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out) == 0 && strcmp(t.read("out/g/one.tmj"), "a\nb\n") == 0);

    // A script that fails, writes nothing, or writes into the source tree: said, and nothing changed.
    char before[2000];
    snprintf(before, sizeof before, "%s", t.read("assets/goldberg.berg"));
    t.put("assets/tools/cut.sh", "echo 'blunt knife' >&2\nexit 4\n");
    KV_CHECK(c, gb("learn", sheet, "--root", root) == 1 && has(g_err.data, "the converter \"cut\" failed (exit 4) on ships/big.sheet: blunt knife. Nothing was changed"));
    t.put("assets/tools/cut.sh", "echo x > \"$(dirname \"$1\")/beside.png\"\n");
    KV_CHECK(c, gb("learn", sheet, "--root", root) == 1 && has(g_err.data, "wrote nothing into its work directory") && has(g_err.data, "1 file under the asset root") && has(g_err.data, "ships/beside.png"));
    KV_CHECK(c, strcmp(t.read("assets/goldberg.berg"), before) == 0);
    // A file no converter takes, and one that is not there.
    KV_CHECK(c, gb("learn", png, "--root", root) == 1 && has(g_err.data, "no converter takes this file"));
    KV_CHECK(c, gb("learn", "/no/such/file.sheet", "--root", root) == 2 && gb("learn") == 2);
    t.free();
}

// ---- a goldberg that stays up -------------------------------------------------------------------

// `goldberg watch` (or any goldberg) left running, its output gathered as it comes.
struct Running {
    Process p;
    Array<char> out, err;
    Array<const char*> argv;
    LocalPath exe;

    template <class... A>
    bool start(A... words) {
        if (!platform_exe_dir(exe)) return false;
        exe.appendf("goldberg");
        const char* const list[] = {words...};
        argv.push(exe.c_str());
        for (const char* w : list) argv.push(w);
        ProcessDesc d;
        d.argv = Span<const char* const>(argv.data, argv.len);
        return p.spawn(d);
    }
    void pump() {
        char buf[4096];
        for (;;) { i32 r = p.read_out(buf, sizeof buf); if (r <= 0) break; if (out.len) --out.len; memcpy(out.push_n(r), buf, (usize)r); out.push(0); }
        for (;;) { i32 r = p.read_err(buf, sizeof buf); if (r <= 0) break; if (err.len) --err.len; memcpy(err.push_n(r), buf, (usize)r); err.push(0); }
    }
    const char* text() { pump(); return out.len ? out.data : ""; }
    // The port the tool's CLI is on, as it says once started with --cli-port 0. 0 if it
    // has not said within ten seconds.
    u16 cli_port() {
        const char said[] = "goldberg: cli on port ";
        for (f64 t0 = time_now(); time_now() - t0 < 10.0; time_sleep(0.005)) {
            pump();
            const char* at = err.len ? strstr(err.data, said) : nullptr;
            if (at && strchr(at, '\n')) return (u16)atoi(at + sizeof said - 1);
        }
        return 0;
    }
    const char* errors() { pump(); return err.len ? err.data : ""; }
    // Waits for the process to end by itself; its exit status, or -1 after `seconds`.
    int wait(f64 seconds) {
        f64 t0 = time_now();
        while (p.running()) { pump(); if (time_now() - t0 > seconds) return -1; time_sleep(0.005); }
        pump();
        return p.code;
    }
    void free() { p.close(); out.free(); err.free(); argv.free(); }
};

// Polls until `fn` holds, for five seconds at most.
template <class F>
bool eventually(Running& r, F fn, f64 seconds = 5.0) {
    f64 t0 = time_now();
    for (;;) {
        r.pump();
        if (fn()) return true;
        if (time_now() - t0 > seconds) return false;
        time_sleep(0.01);
    }
}

// One request to a goldberg's CLI port: the response lines in g_out, true if it ended "ok".
bool ask(Running& r, u16 port, const char* line) {
    g_out.len = 0;
    NetSocket sock;
    if (!net_connect_local(port, &sock)) { g_out.push(0); return false; }
    sock.write_str(line);
    sock.write_str("\n");
    bool ok = false, done = false;
    f64 t0 = time_now();
    while (!done && time_now() - t0 < 5.0) {
        sock.flush();
        r.pump();
        char buf[4096];
        i32 n = sock.read(buf, sizeof buf);
        if (n < 0) break;
        if (n > 0) memcpy(g_out.push_n(n), buf, (usize)n);
        else time_sleep(0.002);
        // The last line says how it went.
        if (g_out.len && g_out.data[g_out.len - 1] == '\n') {
            u32 at = g_out.len - 1;
            while (at > 0 && g_out.data[at - 1] != '\n') --at;
            if (strncmp(g_out.data + at, "ok\n", 3) == 0) { ok = true; done = true; }
            else if (strncmp(g_out.data + at, "err", 3) == 0) done = true;
        }
    }
    sock.close();
    sock.out.free();
    g_out.push(0);
    return ok;
}

bool file_is(Tree& t, const char* rel, const char* content) { return io_is_file(t.path(rel)) && strcmp(t.read(rel), content) == 0; }

// The live session: a watch that stays up while sources and rules change under it.
void test_watch(TestCtx& c) {
    c.begin("goldberg watch");
    if (!process_supported()) return;
    for (int pass = 0; pass < 2; ++pass) {
        const char* backend = pass ? "poll" : "auto";
        Tree t;
        KV_CHECK(c, t.make("kv-goldberg-watch"));
        char root[600], out[600], a_png[600], hud[600];
        snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
        snprintf(out, sizeof out, "%s/out", t.dir.c_str());
        snprintf(a_png, sizeof a_png, "%s/assets/a.png", t.dir.c_str());
        snprintf(hud, sizeof hud, "%s/assets/ui/hud.json", t.dir.c_str());
        t.put("assets/a.png", "a1");
        t.put("assets/ui/hud.json", "{}");
        t.put("assets/ships/ship.png", "ship");
        t.put("assets/goldberg.berg", "{}");

        Running w;
        KV_CHECK(c, w.start("--cli-port", "0", "watch", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", backend));
        u16 port = w.cli_port();
        KV_CHECK(c, port != 0);
        KV_CHECK(c, eventually(w, [&] { return has(w.text(), "3 files, 3 cooked, 0 clean, 0 failed") && has(w.text(), ", watching with "); }));
        KV_CHECK(c, file_is(t, "out/g/a.png", "a1") && file_is(t, "out/g/ui/hud.json", "{}") && file_is(t, "out/g/ships/ship.png", "ship"));

        // A source saved: that one is cooked again, and nothing else.
        t.put("assets/a.png", "a2, saved");
        KV_CHECK(c, eventually(w, [&] { return file_is(t, "out/g/a.png", "a2, saved") && has(w.text(), "3 files, 4 cooked"); }));
        // Saved with the same bytes: nothing is cooked.
        t.put("assets/a.png", "a2, saved");
        time_sleep(0.6);
        KV_CHECK(c, ask(w, port, "status") && has(g_out.data, "game: stable: 3 files, 4 cooked") && has(g_out.data, "0 failed, 0 warned, 0 running, 0 waiting"));

        // A goldberg.berg saved: what it speaks for is solved again, and only what got a
        // different answer is touched.
        t.put("assets/goldberg.berg", R"({ "rules": [ { "match": "ui/**", "meta": { "cook": false } }, { "match": "*.png", "meta": { "filter": "nearest" } } ] })");
        KV_CHECK(c, eventually(w, [&] { return !io_is_file(t.path("out/g/ui/hud.json")); }));
        KV_CHECK(c, eventually(w, [&] { return ask(w, port, "status") && has(g_out.data, "stable: 3 files, 4 cooked"); }) && file_is(t, "out/g/a.png", "a2, saved"));
        // A sidecar arrives and speaks for its stem; it goes, and the stem is as it was.
        t.put("assets/ships/ship.berg", R"({ "meta": { "out": "ships/hero.png" } })");
        KV_CHECK(c, eventually(w, [&] { return file_is(t, "out/g/ships/hero.png", "ship") && !io_is_file(t.path("out/g/ships/ship.png")); }));
        KV_CHECK(c, io_remove(t.path("assets/ships/ship.berg")));
        KV_CHECK(c, eventually(w, [&] { return file_is(t, "out/g/ships/ship.png", "ship") && !io_is_file(t.path("out/g/ships/hero.png")); }));

        // A rule file that stops parsing: it is reported, with its line, and its last good
        // version stays in force. Nothing under it moves.
        t.put("assets/goldberg.berg", "{\n  \"rules\": [\n  }\n");
        KV_CHECK(c, eventually(w, [&] { return ask(w, port, "status") && has(g_out.data, "/assets/goldberg.berg:3: "); }));
        KV_CHECK(c, !io_is_file(t.path("out/g/ui/hud.json")) && file_is(t, "out/g/a.png", "a2, saved") && file_is(t, "out/g/ships/ship.png", "ship"));
        KV_CHECK(c, ask(w, port, "explain g:a.png") && has(g_out.data, "filter") && has(g_out.data, "its last good version is still in force"));
        // Mended: the error is gone, and the new rules are the rules.
        t.put("assets/goldberg.berg", "{}");
        KV_CHECK(c, eventually(w, [&] { return file_is(t, "out/g/ui/hud.json", "{}"); }));
        KV_CHECK(c, eventually(w, [&] { return ask(w, port, "status") && has(g_out.data, "stable") && has(g_out.data, "0 failed") && !has(g_out.data, "goldberg.berg:3"); }));

        // The verbs: explain by path, touch, and a file nobody typed.
        char line[900];
        snprintf(line, sizeof line, "explain \"%s\"", hud); // quoted: a temp directory may have a space in it (C:/Users/A B/...)
        KV_CHECK(c, ask(w, port, line) && has(g_out.data, "ui/hud.json") && has(g_out.data, "type    data") && has(g_out.data, "step    clean"));
        snprintf(line, sizeof line, "goldberg touch \"%s\"", a_png);
        KV_CHECK(c, ask(w, port, line) && has(g_out.data, "touched g:a.png"));
        KV_CHECK(c, !ask(w, port, "explain /no/such/file") && has(g_out.data, "not a file this session knows"));
        t.put("assets/odd.xyz", "?");
        KV_CHECK(c, eventually(w, [&] { return ask(w, port, "status") && has(g_out.data, "1 warned") && has(g_out.data, "  warned   g:odd.xyz: no type"); }));
        KV_CHECK(c, ask(w, port, "ls /ktables/goldberg") && has(g_out.data, "file") && has(g_out.data, "step"));

        // Asked to cook: what a watch does not watch (its output tree) is checked as a cook
        // would. An output changed behind its back is made again, a stray goes to the attic.
        t.put("out/g/ships/ship.png", "tampered");
        t.put("out/g/stray.txt", "nobody's");
        KV_CHECK(c, ask(w, port, "cook") && has(g_out.data, "cooking"));
        KV_CHECK(c, eventually(w, [&] { return has(w.text(), "cooked again"); }));
        KV_CHECK(c, file_is(t, "out/g/ships/ship.png", "ship") && !io_is_file(t.path("out/g/stray.txt")));
        KV_CHECK(c, !ask(w, port, "cook now") && has(g_out.data, "takes nothing"));

        // The project's rule file, which is in no asset root, is seen too.
        t.put("goldberg.berg", R"({ "rules": [ { "match": "*.xyz", "meta": { "cook": false } } ] })");
        KV_CHECK(c, eventually(w, [&] { return !io_is_file(t.path("out/g/odd.xyz")) && ask(w, port, "status") && has(g_out.data, "0 warned"); }));

        // A source deleted: its output goes. A directory of them too.
        KV_CHECK(c, io_remove(t.path("assets/a.png")));
        KV_CHECK(c, eventually(w, [&] { return !io_is_file(t.path("out/g/a.png")); }));
        KV_CHECK(c, io_remove_tree(t.path("assets/ships")));
        KV_CHECK(c, eventually(w, [&] { return !io_is_file(t.path("out/g/ships/ship.png")); }) && file_is(t, "out/g/ui/hud.json", "{}"));

        // A cook of the same tree while the watch has it does nothing, and says why.
        KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && has(g_out.data, "a goldberg watch has this tree (watch "));

        // quit: the state is saved and the watch ends.
        KV_CHECK(c, ask(w, port, "quit") || true);
        KV_CHECK(c, w.wait(5.0) == 0 && has(w.text(), "game: stopped") && io_is_file(t.path(".goldberg-state/out.json")));
        // And the next cook finds everything as the watch left it.
        KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0 && has(g_out.data, "0 cooked, 1 clean, 0 failed"));
        w.free();
        t.free();
    }
}

// A program's connection (docs/PRDs/Krome-Slice-6-PRD.md, "A program's connection to goldberg"):
// a watch writes its port into the output tree, a program that says hello is told `changed PATH`
// for each output that lands and `removed PATH` for each that leaves, status names it, and the
// port file goes when the watch does.
void test_programs(TestCtx& c) {
    c.begin("goldberg programs");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-programs"));
    char root[600], out[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    t.put("assets/a.png", "a1");
    t.put("assets/b.png", "b1");
    Running w;
    KV_CHECK(c, w.start("--cli-port", "0", "watch", "game", "--root", root, "--project", t.dir.c_str(), "--out", out));
    u16 cli_port = w.cli_port();
    KV_CHECK(c, cli_port != 0);
    KV_CHECK(c, eventually(w, [&] { return has(w.text(), ", watching with ") && io_is_file(t.path("out/.goldberg-port")); }));
    u16 port = (u16)atoi(t.read("out/.goldberg-port"));
    KV_CHECK(c, port > 0);
    NetSocket sock;
    KV_CHECK(c, net_connect_local(port, &sock));
    sock.write_str("hello testprog dev\n");
    Array<char> heard{};
    auto listen = [&](const char* want) {
        return eventually(w, [&] {
            sock.flush();
            char buf[1024];
            for (i32 n; (n = sock.read(buf, sizeof buf)) > 0;) { if (heard.len) --heard.len; memcpy(heard.push_n(n), buf, (usize)n); heard.push(0); }
            return heard.len && has(heard.data, want);
        });
    };
    KV_CHECK(c, listen("welcome\n"));
    KV_CHECK(c, eventually(w, [&] { return has(w.text(), "testprog (dev) connected"); }));
    KV_CHECK(c, eventually(w, [&] { return ask(w, cli_port, "status") && has(g_out.data, "  program  testprog (dev)"); }));
    // A save lands, and the program hears it once it is in place.
    t.put("assets/a.png", "a2");
    KV_CHECK(c, listen("changed /assets/g/a.png\n"));
    KV_CHECK(c, file_is(t, "out/g/a.png", "a2"));
    KV_CHECK(c, !has(heard.data, "g/b.png")); // nothing else was cooked
    // A source gone: its output leaves, and the program hears that.
    io_remove(t.path("assets/b.png"));
    KV_CHECK(c, listen("removed /assets/g/b.png\n"));
    // The program goes; the watch says so and carries on.
    sock.close();
    sock.out.free();
    KV_CHECK(c, eventually(w, [&] { return has(w.text(), "testprog went away"); }));
    KV_CHECK(c, eventually(w, [&] { return ask(w, cli_port, "status") && !has(g_out.data, "  program  "); }));
    KV_CHECK(c, ask(w, cli_port, "quit"));
    KV_CHECK(c, w.wait(10.0) == 0);
    KV_CHECK(c, !io_is_file(t.path("out/.goldberg-port")));
    heard.free();
    w.free();
    t.free();
}

// A rule file as the window's Rules and Diff pages have it, through the CLI (berg, berg-preview,
// berg-set): its values with their paths; what an edit would change, with nothing saved; the edit
// saved with every other byte as it was, and cooked.
void test_berg_cli(TestCtx& c) {
    c.begin("goldberg berg cli");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-berg-cli"));
    char root[600], out[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    const char* berg = "{\n  // art, sharp\n  \"rules\": [\n    { \"match\": \"art/*.png\", \"meta\": { \"filter\": \"nearest\" } }\n  ]\n}\n";
    t.put("assets/goldberg.berg", berg);
    t.put("assets/art/a.png", "a");
    t.put("assets/art/b.png", "b");
    t.put("assets/c.png", "c");
    Running w;
    KV_CHECK(c, w.start("--cli-port", "0", "watch", "game", "--root", root, "--project", t.dir.c_str(), "--out", out));
    u16 cli_port = w.cli_port();
    KV_CHECK(c, cli_port != 0);
    KV_CHECK(c, eventually(w, [&] { return has(w.text(), ", watching with "); }));
    KV_CHECK(c, ask(w, cli_port, "berg g:goldberg.berg") && has(g_out.data, "rules 1 match") && has(g_out.data, "\"art/*.png\"")
                && has(g_out.data, "rules 1 meta filter") && has(g_out.data, "\"nearest\""));
    // A preview: the two files under art/, not c.png; nothing written.
    KV_CHECK(c, ask(w, cli_port, "berg-preview g:goldberg.berg rules 1 meta filter linear"));
    KV_CHECK(c, has(g_out.data, "g:art/a.png") && has(g_out.data, "g:art/b.png") && !has(g_out.data, "g:c.png") && has(g_out.data, "filter=\"linear\""));
    KV_CHECK(c, strcmp(t.read("assets/goldberg.berg"), berg) == 0);
    // Nothing changes: said so.
    KV_CHECK(c, ask(w, cli_port, "berg-preview g:goldberg.berg rules 1 meta filter nearest") && has(g_out.data, "no file's answer changes"));
    // Not a value a rule file takes: refused, with why.
    KV_CHECK(c, !ask(w, cli_port, "berg-preview g:goldberg.berg rules 3 meta filter linear") && has(g_out.data, "no element 3"));
    // Set: the value changed and every other byte as it was; the watch sees it and solves again.
    KV_CHECK(c, ask(w, cli_port, "berg-set g:goldberg.berg rules 1 meta filter linear") && has(g_out.data, "saved g:goldberg.berg"));
    const char* want = "{\n  // art, sharp\n  \"rules\": [\n    { \"match\": \"art/*.png\", \"meta\": { \"filter\": \"linear\" } }\n  ]\n}\n";
    KV_CHECK(c, strcmp(t.read("assets/goldberg.berg"), want) == 0);
    KV_CHECK(c, eventually(w, [&] { return ask(w, cli_port, "explain g:art/a.png") && has(g_out.data, "\"linear\""); }));
    // A key a rule did not have is added to its meta.
    KV_CHECK(c, ask(w, cli_port, "berg-set g:goldberg.berg rules 1 meta tags [\"art\"]"));
    KV_CHECK(c, has(t.read("assets/goldberg.berg"), "\"tags\": [\"art\"]") && has(t.read("assets/goldberg.berg"), "// art, sharp"));
    KV_CHECK(c, ask(w, cli_port, "quit"));
    KV_CHECK(c, w.wait(10.0) == 0);
    w.free();
    t.free();
}

// kim's preludes as edges (docs/PRDs/Krome-Slice-6-PRD.md, "Discovered edges, for kim only"): a
// prelude saved checks again the screens that use it, so a screen it breaks fails in the cook
// with its line, and the fix lands it again; a cook of the unchanged tree after runs no step.
void test_kim_edges(TestCtx& c) {
    c.begin("goldberg kim edges");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-kim-edges"));
    char root[600], std_root[600], out[600], dump[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(std_root, sizeof std_root, "krome=%s/std", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    snprintf(dump, sizeof dump, "%s/dump.txt", t.dir.c_str());
    t.put("std/std.kim", "style card { bg=#202430 }\n");
    t.put("assets/ui/a.kim", "use \"krome/std\"\nscreen s {\n  box [card]\n}\n");
    t.put("assets/ui/b.kim", "screen s { box }\n"); // uses nothing
    Running w;
    KV_CHECK(c, w.start("--cli-port", "0", "watch", "game", "--root", root, "--root", std_root, "--project", t.dir.c_str(), "--out", out));
    u16 cli_port = w.cli_port();
    KV_CHECK(c, cli_port != 0);
    KV_CHECK(c, eventually(w, [&] { return has(w.text(), ", watching with ") && io_is_file(t.path("out/g/ui/a.kimb")); }));
    // The prelude loses the style: a.kim fails, at its line; b.kim is not looked at.
    t.put("std/std.kim", "style other { bg=#202430 }\n");
    KV_CHECK(c, eventually(w, [&] { return ask(w, cli_port, "status") && has(g_out.data, "g/ui/a.kim:3: no style 'card'"); }));
    KV_CHECK(c, has(g_out.data, "1 failed"));
    // Back: it checks again and lands.
    t.put("std/std.kim", "style card { bg=#303440 }\n");
    KV_CHECK(c, eventually(w, [&] { return ask(w, cli_port, "status") && has(g_out.data, "stable") && has(g_out.data, "0 failed"); }));
    KV_CHECK(c, ask(w, cli_port, "quit"));
    KV_CHECK(c, w.wait(10.0) == 0);
    w.free();
    // The edges are in the state: a cook after it runs no step, and still checks against them.
    KV_CHECK(c, gb("cook", "game", "--root", root, "--root", std_root, "--project", t.dir.c_str(), "--out", out, "--watch", "none", "--dump", dump) == 0);
    KV_CHECK(c, !has(t.read("dump.txt"), "request run"));
    t.put("std/std.kim", "style nothing { bg=#303440 }\n");
    KV_CHECK(c, gb("cook", "game", "--root", root, "--root", std_root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 1);
    KV_CHECK(c, has(g_err.data, "g/ui/a.kim:3: no style 'card'"));
    t.free();
}


// Two cooks of one tree: the second waits for the first, then finds nothing to do.
// A watch with a small share takes its events a few a tick and writes its state a slice a
// tick. Started on a tree a cook left up to date, it cooks nothing; a change made while it
// runs is cooked, and what it writes is the whole state: after it quits, a cook of the
// same tree has nothing to do. (That nothing is planned until every root's scan is in
// shows only at a size where the scan outgrows the event pool, ticks apart: the heavy
// test's watch phase is the one that would catch it.)
void test_state_slices(TestCtx& c) {
    c.begin("goldberg, a watch with a small share");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-slices"));
    char root[600], out[600], name[64], body[64];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    t.put("assets/goldberg.berg", R"({ "types": { "raw": { "runtime": false } },
  "converters": { "up": { "from": "raw", "to": "text", "shell": "up", "outputs": ["{stem}_*.txt"] } },
  "rules": [ { "match": "*.raw", "meta": { "type": "raw" } } ] })");
    // Ten outputs a run: the work root is the biggest of the three, as in a real cook.
    // Written by the shell itself, no cp: a process started is some 40 ms on Windows, and
    // 3,000 of them were two minutes of the cook, past the minute a run is given here.
    t.put("assets/up.sh", "IFS= read -r text < \"$1\"\nfor i in 0 1 2 3 4 5 6 7 8 9; do printf %s \"$text\" > \"$2/${GOLDBERG_STEM}_$i.txt\"; done\n");
    for (u32 i = 0; i < 300; ++i) {
        snprintf(name, sizeof name, "assets/d%u/f%03u.raw", i / 50, i);
        snprintf(body, sizeof body, "file %u", i);
        t.put(name, body);
    }
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, " 3300 cooked, 0 clean, 0 failed"));
    Running w;
    KV_CHECK(c, w.start("--cli-port", "0", "watch", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--share", "20"));
    u16 port = w.cli_port();
    KV_CHECK(c, port != 0);
    KV_CHECK(c, eventually(w, [&] { return has(w.text(), ", watching with "); }, 30.0));
    KV_CHECK(c, has(w.text(), " 0 cooked, 3300 clean, 0 failed"));
    t.put("assets/d3/f170.raw", "changed while watched");
    KV_CHECK(c, eventually(w, [&] { return file_is(t, "out/g/d3/f170_9.txt", "changed while watched"); }, 30.0));
    KV_CHECK(c, eventually(w, [&] { return ask(w, port, "status") && has(g_out.data, "stable"); }, 30.0));
    KV_CHECK(c, ask(w, port, "quit"));
    KV_CHECK(c, w.wait(10.0) == 0 && has(w.text(), "game: stopped"));
    w.free();
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, has(g_out.data, " 0 cooked, 3300 clean, 0 failed"));
    t.free();
}

void test_lock(TestCtx& c) {
    c.begin("goldberg lock");
    if (!process_supported()) return;
    Tree t;
    KV_CHECK(c, t.make("kv-goldberg-lock"));
    char root[600], out[600];
    snprintf(root, sizeof root, "g=%s/assets", t.dir.c_str());
    snprintf(out, sizeof out, "%s/out", t.dir.c_str());
    t.put("assets/goldberg.berg", R"({ "types": { "slow": {} }, "converters": { "nap": { "from": "slow", "to": "text", "shell": "nap", "outputs": ["{stem}.txt"] } },
  "rules": [ { "match": "*.slow", "meta": { "type": "slow" } } ] })");
    t.put("assets/nap.sh", "sleep 1\necho rested > \"$2/$GOLDBERG_STEM.txt\"\n");
    t.put("assets/one.slow", "z");
    Running first;
    KV_CHECK(c, first.start("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none"));
    time_sleep(0.3);
    f64 t0 = time_now();
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none") == 0);
    KV_CHECK(c, time_now() - t0 > 0.5 && has(g_out.data, "0 cooked, 2 clean") && file_is(t, "out/g/one.txt", "rested\n"));
    KV_CHECK(c, first.wait(5.0) == 0 && has(first.text(), "2 cooked"));
    first.free();
    // One that will not wait says who has the tree.
    Running again;
    t.put("assets/one.slow", "zz");
    KV_CHECK(c, again.start("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none"));
    time_sleep(0.3);
    KV_CHECK(c, gb("cook", "game", "--root", root, "--project", t.dir.c_str(), "--out", out, "--watch", "none", "--lock-wait", "0") == 2 && has(g_err.data, "another goldberg (cook "));
    KV_CHECK(c, again.wait(5.0) == 0);
    again.free();
    t.free();
}

} // namespace

int main(int argc, char** argv) {
    // As a converter for test_exec: `goldberg_tests --upper IN OUT` writes IN upper-cased.
    if (argc == 4 && !strcmp(argv[1], "--upper")) {
        FILE* in = fopen(argv[2], "rb");
        FILE* out = in ? fopen(argv[3], "wb") : nullptr;
        if (!out) { if (in) fclose(in); fprintf(stderr, "cannot convert %s\n", argv[2]); return 1; }
        for (int ch; (ch = fgetc(in)) != EOF;) fputc(ch >= 'a' && ch <= 'z' ? ch - 32 : ch, out);
        fclose(in);
        return fclose(out) == 0 ? 0 : 1;
    }
    TestCtx c;
    test_rules(c);
    test_mistakes(c);
    test_cook(c);
    test_long_paths(c);
    test_scripts(c);
    test_exec(c);
    test_kim(c);
    test_colliders(c);
    test_skins(c);
    test_level(c);
    test_level3_map(c);
    test_learn(c);
    test_watch(c);
    test_programs(c);
    test_kim_edges(c);
    test_berg_cli(c);
    test_state_slices(c);
    test_lock(c);
    g_out.free();
    g_err.free();
    names_shutdown();
    mem_shutdown();
    return test_report(c, "goldberg_tests");
}
