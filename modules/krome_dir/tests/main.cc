// krome_dir (krome_dir.h) against skins written to temporary directories: two open at once, each
// at its place, using a prelude the program gave Krome and its own script; a save taken and a
// save with a mistake kept back; a path out of the skin, a check's mistake and a script where
// none is allowed each refused with its file and line; closing takes the mount away.
#include "korvid/krome_dir/krome_dir.h"
#include "korvid/asset/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/kbor.h"
#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/path.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/kim/kim.h"
#include "korvid/krome/krome.h"
#include "korvid/krome/module.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/module.h"
#include <string.h>

namespace {

using namespace kv;

void frames(Engine& e, u32 n) {
    for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); engine_frame_cycle(e, 1.0 / 60.0); }
}

template <class F> bool until(Engine& e, F done, f64 seconds = 5.0) {
    f64 t0 = time_now();
    while (time_now() - t0 < seconds) {
        frames(e, 1);
        if (done()) return true;
        time_sleep(0.005);
    }
    return false;
}

bool put(const PathBuf& dir, const char* rel, const char* text) {
    LocalPath p, d;
    p.setf("%s/%s", dir.c_str(), rel);
    path_dir(p.c_str(), d);
    io_make_dirs(d.c_str());
    return io_write_file(p.c_str(), text, strlen(text));
}

// The text a node shows, by id.
const char* shown(Engine& e, Name screen, const char* id) {
    const KromeTree* t = krome_tree(e, screen);
    if (!t) return "";
    u32 n = krome_find(*t, name_intern(id));
    if (n == KROME_NONE) return "";
    u32 at = t->nodes[n].shown != KROME_NONE ? t->nodes[n].shown : t->nodes[n].text;
    return at == KROME_NONE ? "" : t->strings.data + at;
}

const char* image_of(Engine& e, Name screen, const char* id) {
    const KromeTree* t = krome_tree(e, screen);
    u32 n = t ? krome_find(*t, name_intern(id)) : KROME_NONE;
    return n == KROME_NONE ? "" : name_str(t->looks[t->nodes[n].look].image);
}

bool has_error(const KimErrors& errs, const char* file_end, u32 line, const char* text) {
    for (u32 i = 0; i < errs.count; ++i) {
        const KimError& x = errs.list[i];
        usize fl = x.file ? strlen(x.file) : 0, el = strlen(file_end);
        bool file_ok = fl >= el && !strcmp(x.file + fl - el, file_end);
        if (file_ok && (!line || x.line == line) && strstr(x.text, text)) return true;
    }
    for (u32 i = 0; i < errs.count; ++i) {
        char l[400];
        errs.format_one(i, l, sizeof l);
        KV_INFO("test", "had: %s", l);
    }
    return false;
}

const char* k_prelude = "style card { pad=4 }\n";

const char* skin_main(const char* label) {
    static char buf[400];
    format(buf, sizeof buf,
           "use \"t/pre\"\n"
           "use \"skins/%%s/parts\"\n"
           "script \"main.lua\"\n"
           "screen main {\n"
           "  box [card] {\n"
           "    text \"%s {count}\" id=label\n"
           "    image \"img/a.png\" id=pic\n"
           "    chip\n"
           "  }\n"
           "}\n", label);
    return buf;
}

const char* k_parts = "def chip { box w=4 h=4 }\n";
const char* k_lua = "return { model = { count = 7 } }\n";

// A skin written whole: main.kim using the program's prelude and its own parts, its script.
bool write_skin(const PathBuf& dir, const char* name, const char* label) {
    char main[400];
    format(main, sizeof main, skin_main(label), name);
    return put(dir, "main.kim", main) && put(dir, "parts.kim", k_parts) && put(dir, "main.lua", k_lua) &&
           put(dir, "img/a.png", "not a picture: the test reads the tree, not the pixels");
}

} // namespace

void test_krome_dir(TestCtx& c) {
    c.begin("krome_dir");
    LocalPath blue, green, bad, unchecked, scripted;
    KV_CHECK(c, io_make_temp_dir("kv-skin-blue", blue) && io_make_temp_dir("kv-skin-green", green) &&
                io_make_temp_dir("kv-skin-bad", bad) && io_make_temp_dir("kv-skin-unchecked", unchecked) &&
                io_make_temp_dir("kv-skin-scripted", scripted));
    KV_CHECK(c, write_skin(blue, "blue", "Blue") && write_skin(green, "green", "Green"));

    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module, &asset_module, &krome_module, &krome_dir_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    krome_viewport(e, 400, 300, 1.0f);
    Array<u8> pre{};
    KimErrors pe;
    KV_CHECK(c, kim_compile(k_prelude, strlen(k_prelude), "t/pre.kim", pre, pe));
    krome_provide(e, "t/pre.kimb", pre.data, pre.len);
    pre.free();

    // Two skins at once, each at its place, each screen opened by it.
    KimErrors errs;
    KromeSkin b = krome_dir_open(e, {.dir = blue.c_str(), .name = "blue"}, &errs);
    KromeSkin g = krome_dir_open(e, {.dir = green.c_str(), .name = "green"}, &errs);
    KV_CHECK(c, b.id && g.id && errs.total == 0);
    KV_CHECK(c, krome_dir_place(e, b) && !strcmp(krome_dir_place(e, b), "/assets/skins/blue"));
    Name bs = krome_open(e, "/assets/skins/blue/main.kimb", "main");
    Name gs = krome_open(e, "skins/green/main.kimb", "main");
    KV_CHECK(c, until(e, [&] { return krome_ready(e, bs) && krome_ready(e, gs); }));
    KV_CHECK(c, !strcmp(shown(e, bs, "label"), "Blue 7") && !strcmp(shown(e, gs, "label"), "Green 7")); // its script ran
    KV_CHECK(c, !strcmp(image_of(e, bs, "pic"), "/assets/skins/blue/img/a.png"));
    KV_CHECK(c, !strcmp(image_of(e, gs, "pic"), "/assets/skins/green/img/a.png"));
    KV_CHECK(c, krome_dir_open(e, {.dir = green.c_str(), .name = "GREEN"}, &errs).id == 0); // its place is open
    errs = KimErrors{};

    // A save taken: the screen rebuilt, the model kept.
    krome_set(e, bs, "count", 9.0);
    frames(e, 2);
    char main[400];
    time_sleep(0.02);
    format(main, sizeof main, skin_main("Navy"), "blue");
    KV_CHECK(c, put(blue, "main.kim", main));
    KV_CHECK(c, until(e, [&] { return !strcmp(shown(e, bs, "label"), "Navy 9"); }));
    KV_CHECK(c, krome_dir_stats(e).taken >= 1 && !krome_dir_errors(e, b));

    // A save with a mistake kept back: the screen keeps what it had, the mistake is the skin's.
    KV_CHECK(c, put(blue, "main.kim", "screen main {\n  frobnicate\n}\n"));
    KV_CHECK(c, until(e, [&] { return krome_dir_errors(e, b) != nullptr; }));
    KV_CHECK(c, krome_dir_errors(e, b) && has_error(*krome_dir_errors(e, b), "/assets/skins/blue/main.kim", 2, "frobnicate"));
    frames(e, 3);
    KV_CHECK(c, !strcmp(shown(e, bs, "label"), "Navy 9"));

    // A path out of the skin: refused at its line, and nothing is left mounted.
    KV_CHECK(c, put(bad, "main.kim", "screen main {\n  image \"../../mygame/save.json\"\n}\n"));
    KV_CHECK(c, krome_dir_open(e, {.dir = bad.c_str(), .name = "bad"}, &errs).id == 0);
    KV_CHECK(c, has_error(errs, "/assets/skins/bad/main.kim", 2, "is /assets/mygame/save.json, outside /assets/skins/bad"));
    KV_CHECK(c, platform_io(e)->locate("/assets/skins/bad/main.kim") < 0);
    errs = KimErrors{};

    // A mistake the check finds, with its file and line.
    KV_CHECK(c, put(unchecked, "main.kim", "use \"t/pre\"\nscreen main {\n  box [nostyle]\n}\n"));
    KV_CHECK(c, krome_dir_open(e, {.dir = unchecked.c_str(), .name = "unchecked"}, &errs).id == 0);
    KV_CHECK(c, has_error(errs, "/assets/skins/unchecked/main.kim", 3, "nostyle"));
    errs = KimErrors{};

    // A skin opened without scripts: a script line is a mistake; a name that is not one segment.
    KV_CHECK(c, put(scripted, "main.kim", "script \"s.lua\"\nscreen main { box }\n") && put(scripted, "s.lua", "return {}"));
    KV_CHECK(c, krome_dir_open(e, {.dir = scripted.c_str(), .name = "scripted", .scripts = false}, &errs).id == 0);
    KV_CHECK(c, has_error(errs, "/assets/skins/scripted/main.kim", 1, "without scripts"));
    KV_CHECK(c, krome_dir_open(e, {.dir = scripted.c_str(), .name = "a/b"}, nullptr).id == 0);
    KV_CHECK(c, krome_dir_open(e, {.dir = scripted.c_str(), .at = "/user/x"}, nullptr).id == 0);
    KromeSkin at = krome_dir_open(e, {.dir = scripted.c_str(), .at = "/assets/mine/skin"}, nullptr);
    KV_CHECK(c, at.id && !strcmp(krome_dir_place(e, at), "/assets/mine/skin"));

    // Closing: the mount goes; the other skin stays.
    krome_close(e, gs);
    krome_dir_close(e, g);
    KV_CHECK(c, platform_io(e)->locate("/assets/skins/green/main.lua") < 0);
    KV_CHECK(c, platform_io(e)->locate("/assets/skins/blue/main.lua") >= 0);
    KV_CHECK(c, krome_dir_stats(e).open == 2);

    engine_shutdown(e);
    io_remove_tree(blue.c_str());
    io_remove_tree(green.c_str());
    io_remove_tree(bad.c_str());
    io_remove_tree(unchecked.c_str());
    io_remove_tree(scripted.c_str());
}

int main() {
    kv::TestCtx c;
    test_krome_dir(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "krome_dir_tests");
}
