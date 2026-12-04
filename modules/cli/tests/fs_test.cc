// The filesystem through cli_run: the root lists the mounts, a module is a directory under
// /ktables, rows and components and fields are nodes, a field patches through the schema,
// the clock patches through the engine, relative paths resolve against a working
// directory, and bad paths fail with their name. /assets shows the tree the queue reads,
// its mounts merged; cat gives a file's bytes and refuses an object.
#include "korvid/cli/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/platform/module.h"
#include "korvid/platform/io.h"
#include "korvid/pack/zip.h"
#include "korvid/core/memory.h"
#include "korvid/core/path.h"
#include <stdlib.h>
#include <string.h>

namespace {

using namespace kv;

struct Health { i32 hp; };
struct Pos { f32 x, y; f32 size[2]; };
struct Tag { char name[12]; };
constinit const FieldDesc k_health_fields[] = {KV_FIELDS(Health, hp)};
constinit const FieldDesc k_pos_fields[]    = {KV_FIELDS(Pos, x, y, size)};
constinit const FieldDesc k_tag_fields[]    = {KV_FIELDS(Tag, name)};
constinit const ComponentDesc k_components[] = {KV_COMPONENT(Health, k_health_fields, CompPrev), KV_COMPONENT(Pos, k_pos_fields), KV_COMPONENT(Tag, k_tag_fields)};
constinit const KTableDesc k_ktables[] = {
    {.name = ".ship", .components = "Health, Pos, Tag", .capacity = 8},
    {.name = ".rock", .components = "Pos", .capacity = 64},
};
struct Transport { f64 position; u32 state; };
constinit const FieldDesc k_transport_fields[] = {KV_FIELDS(Transport, position, state)};
constinit const ResourceDesc k_resources[] = {{".score"}, {.name = ".transport", .fields = k_transport_fields, .cosmetic = true}};
Transport g_transport{1.5, 2};
bool g_startup(Engine& e, ModuleInstance& self) { return engine_publish(e, self, ".transport", &g_transport); }
void noop(TickContext&) {}
constinit const SystemDesc k_systems[] = {{.name = ".move", .phase = Phase::Sim, .fn = noop, .writes = "*.Pos"}};
constinit const TriggerDesc k_triggers[] = {{.name = ".death", .field = ".ship.Health.hp", .edge = TriggerEdge::CrossedBelow, .value = 1.0}};
KV_MODULE_DEFINE(k_g) = {.name = "game", .components = k_components, .ktables = k_ktables, .resources = k_resources, .systems = k_systems, .triggers = k_triggers,
                         .startup = g_startup};

// Collects a request's lines, of any length.
struct Out {
    LocalPath lines[32];
    u32  n = 0;
    void clear() { n = 0; }
    bool has(const char* needle) const { for (u32 i = 0; i < n; ++i) if (strstr(lines[i].c_str(), needle)) return true; return false; }
};
void sink(void* user, const char* line) {
    Out& o = *(Out*)user;
    if (o.n < 32) o.lines[o.n++].set(line);
}
bool to_file(void* user, const void* p, usize n) { return ((IoFileWriter*)user)->write(p, n); }

} // namespace

void test_cli_fs(kv::TestCtx& c) {
    using namespace kv;
    c.begin("cli_fs");
    const ModuleDesc* const list[] = {&platform_module, &cli_module, &k_g};
    // Nothing mounted but what the test mounts: /assets counts its mounts below, and a test
    // binary with no <exe>.assets beside it mounts bin/assets/ when one is there (a stale
    // one was, in the Windows build tree).
    PlatformMounts none;
    none.none = true;
    platform_configure_mounts(none);
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    platform_configure_mounts(PlatformMounts{}); // the default again, for the next engine
    KTable* ships = engine_ktable(e, "game.ship");
    KTable* rocks = engine_ktable(e, "game.rock");
    Handle ship = ships->spawn(Health{3}, Pos{1, 2, {5, 6}});
    for (u32 i = 0; i < 5; ++i) rocks->spawn(Pos{(f32)i, 0, {1, 1}});
    rocks->destroy(rocks->handle_at(2));
    Out o;
    auto run = [&](const char* line) { o.clear(); return cli_run(e, line, sink, &o); };

    // The root and a mount.
    KV_CHECK(c, run("ls /") && o.has("ktables/") && o.has("clock/") && o.has("systems/"));
    KV_CHECK(c, run("ls /ktables") && o.has("game/") && o.n == 1);
    KV_CHECK(c, run("ls /ktables/game") && o.has("ship/") && o.has("rock/") && o.has("1 live of 8"));
    KV_CHECK(c, run("ls /ktables/game/rock") && o.n == 4 && o.has("0/") && !o.has("2/")); // the dead slot is not listed

    // Rows, components, fields; patching a field goes through the schema.
    KV_CHECK(c, run("print /ktables/game/ship/0") && o.has("Health{hp=3}") && o.has("Pos{x=1, y=2, size=(5, 6)}"));
    KV_CHECK(c, run("ls /ktables/game/ship/0") && o.has("Health/") && o.has("Pos/"));
    KV_CHECK(c, run("ls /ktables/game/ship/0/Pos") && o.n == 3 && o.has("size") && o.has("5 6"));
    KV_CHECK(c, run("print /ktables/game/ship/0/Health/hp") && o.n == 1 && strcmp(o.lines[0].c_str(), "3") == 0);
    KV_CHECK(c, run("patch /ktables/game/ship/0/Health/hp 1") && ships->get<Health>(ship)->hp == 1);
    KV_CHECK(c, run("patch /ktables/game/ship/0/Pos/x 7.5") && ships->get<Pos>(ship)->x == 7.5f);
    KV_CHECK(c, run("patch /ktables/game/ship/0/Pos/size 3 4") && ships->get<Pos>(ship)->size[0] == 3.0f && ships->get<Pos>(ship)->size[1] == 4.0f);
    KV_CHECK(c, !run("patch /ktables/game/ship/0/Pos/size 1") && o.has("takes 2 values"));
    KV_CHECK(c, !run("patch /ktables/game/ship/0/Pos/x 1 2") && o.has("takes 1 value"));
    // A string field: UTF-8 in and out, words joined, truncated at a character boundary.
    KV_CHECK(c, run("patch /ktables/game/ship/0/Tag/name \"Ga\xc3\xaf" "a\" one") && strcmp(ships->get<Tag>(ship)->name, "Ga\xc3\xaf" "a one") == 0);
    KV_CHECK(c, run("print /ktables/game/ship/0/Tag/name") && o.n == 1 && strcmp(o.lines[0].c_str(), "\"Ga\xc3\xaf" "a one\"") == 0);
    KV_CHECK(c, run("ls /ktables/game/ship/0/Tag") && o.has("\"Ga\xc3\xaf" "a one\""));
    KV_CHECK(c, run("patch /ktables/game/ship/0/Tag/name \xe2\x80\x94\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94") && strcmp(ships->get<Tag>(ship)->name, "\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94") == 0);
    KV_CHECK(c, !run("print /ktables/game/ship/3") && o.has("no such path"));
    KV_CHECK(c, !run("ls /nowhere") && o.has("no such path: /nowhere"));

    // The engine's other mounts know this module.
    KV_CHECK(c, run("ls /systems/game") && o.has("move") && o.has("sim, level"));
    KV_CHECK(c, run("print /systems/game/move") && o.has("writes: game.rock.Pos, game.ship.Pos")); // ktables by name
    KV_CHECK(c, run("ls /triggers/game") && o.has("death") && o.has("game.ship.Health.hp crossed below 1"));
    KV_CHECK(c, run("print /resources/game/score") && o.has("declared, nothing published") && !o.has("fields"));
    // A cosmetic resource's fields, and its values through them (KR17).
    KV_CHECK(c, run("print /resources/game/transport") && o.has("fields (cosmetic, not hashed): f64 position, u32 state") &&
                o.has("position=1.5") && o.has("state=2"));
    KV_CHECK(c, run("ls /events") && o.has("Spawned") && o.has("StateEdge"));
    KV_CHECK(c, run("print /modules/game") && o.has("2 ktables") && o.has("1 triggers"));

    // The clock: read, then patch; a bad rate is refused with a reason.
    KV_CHECK(c, run("print /clock/paused") && strcmp(o.lines[0].c_str(), "0") == 0);
    KV_CHECK(c, run("patch /clock/paused 1") && e.clock.paused);
    KV_CHECK(c, run("patch /clock/rate 0.5") && e.clock.rate == 0.5);
    KV_CHECK(c, !run("patch /clock/rate 0") && o.has("positive"));
    KV_CHECK(c, !run("patch /clock/tick 5") && o.has("read-only"));
    KV_CHECK(c, run("patch /clock/paused 0") && !e.clock.paused);

    // Relative paths against a working directory: no session here, so cwd is the root and
    // cd is refused; the resolver still applies . and .. and folds slashes.
    KV_CHECK(c, !run("cd /ktables") && o.has("no session"));
    KV_CHECK(c, run("pwd") && strcmp(o.lines[0].c_str(), "/") == 0);
    KV_CHECK(c, run("ls ktables//game/./ship/../rock") && o.n == 4);
    KV_CHECK(c, run("ls -n 2 /ktables/game/rock") && o.n == 3 && o.has("and 2 more"));
    KV_CHECK(c, run("print /ktables/game/ship") && o.has("1 live of 8") && o.has("Health (prev)"));
    KV_CHECK(c, run("help") && o.has("the filesystem"));

    // Any length (engine slice 15, P2): 5,000 bytes of segments walked back up by as many
    // "..", and a name of 300 bytes kept whole.
    {
        CliContext ctx;
        ctx.engine = &e;
        LocalPath arg, out, cwd;
        cwd.set("/ktables");
        ctx.cwd = &cwd;
        for (u32 i = 0; i < 500; ++i) arg.append("seg00000/");
        for (u32 i = 0; i < 500; ++i) arg.append("../");
        arg.append("game");
        KV_CHECK(c, arg.len() > 5000 && cli_resolve(ctx, arg.c_str(), out) && !strcmp(out.c_str(), "/ktables/game"));
        arg.set("/x/");
        for (u32 i = 0; i < 300; ++i) arg.append('n');
        KV_CHECK(c, cli_resolve(ctx, arg.c_str(), out) && out.len() == 303);
    }

    // /assets (engine slice 15, P12): a directory and a pack mounted, listed as one tree, the
    // newer mount's file shown where both have one; a mount's place is a directory; print
    // names where a file is read from; cat gives its bytes, as hex lines here (no TCP session).
    {
        IoQueue* q = platform_io(e);
        LocalPath dir, far, file, pack, place, up;
        KV_CHECK(c, q && io_make_temp_dir("korvid-clicat", dir));
        file.setf("%s/ui/hello.txt", dir.c_str());
        path_dir(file.c_str(), up);
        KV_CHECK(c, io_make_dirs(up.c_str()) && io_write_file(file.c_str(), "hello, tree\n", 12));
        file.setf("%s/ui/both.txt", dir.c_str());
        KV_CHECK(c, io_write_file(file.c_str(), "dir", 3));
        // A path of 5,000 bytes in the tree, more than the OS takes: a directory mounted at a
        // place of 4,992 bytes, its file "far.bin" under it.
        KV_CHECK(c, io_make_temp_dir("korvid-clifar", far));
        file.setf("%s/far.bin", far.c_str());
        KV_CHECK(c, io_write_file(file.c_str(), "far", 3));
        place.set("/assets/deep");
        for (u32 i = 0; place.len() < 4900; ++i) place.appendf("/d%07u", i);
        place.append('/');
        while (place.len() < 4992) place.append('n');
        PackWriteFile files[] = {{"ui/both.txt", "pack", 4}, {"ui/packed.txt", "in a pack", 9}};
        pack.setf("%s/skin.kpak", dir.c_str());
        IoFileWriter w;
        const char* why = nullptr;
        {
            MemScope scope;
            KV_CHECK(c, w.open(pack.c_str()) && kpak_write(Span<const PackWriteFile>{files, 2}, to_file, &w, mem_scratch(), &why) && w.close());
        }
        KV_CHECK(c, q->mount(dir.c_str(), "/assets") && q->mount(pack.c_str(), "/assets") && q->mount(dir.c_str(), "/assets/skins/blue") &&
                    q->mount(far.c_str(), place.c_str()));
        KV_CHECK(c, run("ls /") && o.has("assets/") && o.has("user/"));
        KV_CHECK(c, run("ls /assets") && o.has("ui/") && o.has("skins/") && o.has("deep/") && o.has("skin.kpak"));
        KV_CHECK(c, run("ls /assets/ui") && o.n == 3 && o.has("hello.txt") && o.has("12 bytes") && o.has("packed.txt") && o.has("both.txt") && !o.has("3 bytes")); // the pack's, newer
        KV_CHECK(c, run("ls /assets/skins") && o.n == 1 && o.has("blue/"));
        KV_CHECK(c, run("print /assets") && o.n == 4 && o.has("/assets/skins/blue") && strstr(o.lines[2].c_str(), "pack"));
        KV_CHECK(c, run("print /assets/ui/both.txt") && o.has("4 bytes, read from the pack"));
        KV_CHECK(c, run("print /assets/skins/blue/ui/hello.txt") && o.has("12 bytes, read from the directory"));
        KV_CHECK(c, run("cat /assets/ui/hello.txt") && o.n == 1 && o.has("68 65 6c 6c 6f") && o.has("hello, tree."));
        KV_CHECK(c, run("cat /assets/ui/packed.txt") && o.n == 1 && o.has("in a pack"));
        KV_CHECK(c, !run("cat /assets/ui") && o.has("is a directory"));
        KV_CHECK(c, !run("cat /assets/ui/nothing.txt") && o.has("no such path"));
        KV_CHECK(c, !run("cat /ktables/game/ship/0/Health/hp") && o.has("is an object: print describes it"));
        KV_CHECK(c, !run("cat /ktables/game/ship") && o.has("is an object")); // a directory of objects
        KV_CHECK(c, !run("cat /") && o.has("is a directory"));
        // The 5,000 bytes: listed in their directory, the place's last name in its parent,
        // described, read.
        LocalPath line;
        line.setf("ls %s", place.c_str());
        KV_CHECK(c, run(line.c_str()) && o.n == 1 && o.has("far.bin") && o.has("3 bytes"));
        const char* last = strrchr(place.c_str(), '/');
        line.setf("ls %.*s", (int)(last - place.c_str()), place.c_str());
        KV_CHECK(c, run(line.c_str()) && o.n == 1 && o.has(last + 1));
        line.setf("print %s/far.bin", place.c_str());
        KV_CHECK(c, run(line.c_str()) && o.has("3 bytes, read from the directory") && o.lines[0].len() > 5000);
        line.setf("cat %s/far.bin", place.c_str());
        KV_CHECK(c, line.len() == 5004 && run(line.c_str()) && o.has("66 61 72"));
        KV_CHECK(c, q->unmount(place.c_str()) && q->unmount("/assets/skins/blue") && q->unmount("/assets") && q->unmount("/assets"));
        KV_CHECK(c, io_remove_tree(dir.c_str()) && io_remove_tree(far.c_str()));
    }

    // No sink: the lines are discarded, and the result is still the request's.
    KV_CHECK(c, cli_run(e, "print /ktables/game/ship", nullptr, nullptr));
    KV_CHECK(c, cli_run(e, "help", nullptr, nullptr));
    KV_CHECK(c, !cli_run(e, "ls /nowhere", nullptr, nullptr));
    KV_CHECK(c, !cli_run(e, "no such command", nullptr, nullptr));

    engine_shutdown(e);
}
