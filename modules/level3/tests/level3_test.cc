// A level through `level`, with no renderer: a .lok and its model written to a scratch
// tree, loaded behind the transition (the level is not ready until its model is), built by
// a handler that calls level3_spawn: its pieces as rows where the file has them, its static
// world answering collision3's queries, its light a row, its entities read by name, class
// and property. A switch to another level takes the first one's rows and static world
// away; a file read again asks for the level again, and the build says "reload".
#include "korvid/level3/level3.h"
#include "korvid/level3/module.h"
#include "korvid/asset/module.h"
#include "korvid/asset/reload.h"
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/path.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/debug3/module.h"
#include "korvid/level/module.h"
#include "korvid/light3/light3.h"
#include "korvid/light3/module.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/mesh3/module.h"
#include "korvid/model3/module.h"
#include "korvid/mok/mok.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/scene/module.h"
#include "korvid/scene3/module.h"
#include "korvid/sprite/module.h"
#include <string.h>

namespace {

using namespace kv;

struct Seen {
    u32    builds = 0, entities = 0;
    Handle root;
    char   entry[32] = {};
    char   first_class[32] = {};
    Hit3   down;
};
Seen g;

void on_build(TickContext& ctx, Span<const LevelBuild> builds) {
    for (const LevelBuild& b : builds) {
        ++g.builds;
        format(g.entry, sizeof g.entry, "%s", b.entry);
        g.root = level3_spawn(ctx, b);
        Span<const LokEntity> ents = level3_entities(*ctx.engine);
        g.entities = ents.len;
        format(g.first_class, sizeof g.first_class, "%s", ents.len ? level3_entity_class(*ctx.engine, ents[0]) : "");
    }
}
// Sim: the static world under (1, 5, 1), as a game's system would ask.
void sys_probe(TickContext& ctx) { g.down = collision3_ray(ctx, ray3{point3{1, 5, 1}, vec3{0, -1, 0}}, 20.0f, 0xFFFFFFFFu); }

constinit const SystemDesc k_systems[] = {
    {.name = ".probe", .phase = Phase::Sim, .fn = sys_probe, .reads = "*[Collider3].Transform3, *[Collider3].Collider3"},
};
constinit const HandlerDesc k_handlers[] = {
    {.name = ".build", KV_ON(LevelBuild, on_build), .phase = Phase::Sim, .writes = "level3.root, level3.piece, level3.light"},
};
KV_MODULE_DEFINE(k_lt) = {.name = "lt", .systems = k_systems, .handlers = k_handlers};

bool write_file(const char* dir, const char* name, const Array<u8>& bytes) {
    char path[700];
    format(path, sizeof path, "%s/%s", dir, name);
    return io_write_file(path, bytes.data, bytes.len);
}

// A model of two nodes: "slab" with a triangle to draw, and "empty" with none.
void make_model(Array<u8>& out) {
    MokWriter w;
    w.init(mem_general());
    for (u32 i = 0; i < 3; ++i) {
        MokVertex v{};
        v.pos[0] = (u16)(i == 1 ? 65535 : 0);
        v.pos[2] = (u16)(i == 2 ? 65535 : 0);
        w.vertices.push(v);
    }
    const u16 idx[3] = {0, 1, 2};
    memcpy(w.indices.push_n(6), idx, 6);
    MokPrimitive p{};
    p.material = kMokNone; p.vertex_count = 3; p.index_count = 3; p.index_width = 2;
    p.box_max[0] = p.box_max[2] = 1.0f;
    w.primitives.push(p);
    w.meshes.push(MokMesh{w.add_string("slab"), 0, 1, 0});
    MokNode slab{};
    slab.name = w.add_string("slab"); slab.parent = kMokNone; slab.mesh = 0; slab.extras = kMokNone;
    slab.rotation[3] = 1; slab.scale[0] = slab.scale[1] = slab.scale[2] = 1;
    w.nodes.push(slab);
    MokNode empty = slab;
    empty.name = w.add_string("empty"); empty.mesh = kMokNone;
    w.nodes.push(empty);
    w.roots.push(0);
    w.roots.push(1);
    w.write(out);
    w.free();
}

// A level: `slabs` pieces in a row, a floor 8 m square at `floor_y` (surface 7), a spawn
// point with a property, a torch.
void make_level(Array<u8>& out, u32 slabs, f32 floor_y) {
    LokWriter w;
    w.init(mem_general());
    u32 model = w.add_model("level3_test/kit.mok");
    for (u32 i = 0; i < slabs; ++i) {
        LokPiece p{};
        p.model = model; p.node = 0;
        p.translation[0] = 2.0f * (f32)i; p.translation[1] = floor_y;
        p.rotation[3] = 1; p.scale[0] = p.scale[1] = p.scale[2] = 2.0f;
        w.pieces.push(p);
    }
    LokPiece none{};
    none.model = model; none.node = 1; none.rotation[3] = 1; none.scale[0] = none.scale[1] = none.scale[2] = 1;
    w.pieces.push(none); // a node with nothing to draw: no row
    Static3Writer s;
    s.init(mem_general());
    u32 a = s.add_vertex(point3{-4, floor_y, -4}), b = s.add_vertex(point3{4, floor_y, -4}), c = s.add_vertex(point3{4, floor_y, 4}), d = s.add_vertex(point3{-4, floor_y, 4});
    s.add_triangle(a, c, b, 1, 7);
    s.add_triangle(a, d, c, 1, 7);
    s.write(w.static_block);
    s.free();
    LokEntity spawn{};
    spawn.name = w.add_string("start"); spawn.cls = w.add_string("player_start");
    spawn.translation[0] = 1; spawn.translation[1] = floor_y; spawn.translation[2] = 2; spawn.rotation[3] = 1;
    spawn.first_prop = w.props.len;
    w.props.push(LokProp{w.add_string("facing"), (u32)LokPropType::Float, math_bits::of(90.0f), 0});
    spawn.prop_count = 1;
    w.entities.push(spawn);
    w.lights.push(LokLight{{0, floor_y + 2, 0}, {1, 0.5f, 0.2f}, 30.0f, 6.0f});
    w.write(out);
    w.free();
}

} // namespace

void test_level3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("level3");
    const ModuleDesc* const list[] = {&platform_module, &asset_module, &sprite_module, &scene_module, &scene3_module, &mesh3_module, &light3_module, &debug3_module,
                                      &collision3_module, &model3_module, &level_module, &level3_module, &k_lt};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    LocalPath scratch;
    KV_CHECK(c, io_make_temp_dir("korvid-level3-test", scratch) && platform_io(e)->mount_dir(scratch.c_str()));
    char dir[512];
    format(dir, sizeof dir, "%s/level3_test", scratch.c_str());
    io_make_dirs(dir);
    Array<u8> bytes;
    bytes.alloc = mem_general();
    make_model(bytes);
    KV_CHECK(c, write_file(dir, "kit.mok", bytes));
    bytes.clear();
    make_level(bytes, 3, 0.0f);
    KV_CHECK(c, write_file(dir, "cellar.lok", bytes));
    bytes.clear();
    make_level(bytes, 5, 10.0f);
    KV_CHECK(c, write_file(dir, "attic.lok", bytes));

    const LevelDesc levels[] = {{"cellar", "level3_test/cellar.lok", 0}, {"attic", "level3_test/attic.lok", 0}};
    LevelConfig cfg;
    cfg.levels = levels;
    cfg.load = level3_load;
    KV_CHECK(c, level_catalog(e, cfg));
    auto frames = [&](u32 n) { for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); engine_frame_cycle(e, 1.0 / 60.0); } };
    // Until the handler has built `n` levels in all and the last is live, and a sim tick has run in
    // it. Up to 10 s, not a count of frames: the level's file is read on the I/O queue, and 900
    // frames were too few for that on a loaded machine (every suite at once in the Android
    // emulator). The frames yield a moment each, so the queue's workers get the CPU.
    auto until_built = [&](u32 n) {
        for (f64 until = time_now() + 10.0; (g.builds < n || level_state(e) != LevelState::Active) && time_now() < until;) { frames(1); time_sleep(0.001); }
        if (g.builds < n || level_state(e) != LevelState::Active)
            KV_ERROR("test", "level3: %u of %u levels built in 10 s, the level %s", g.builds, n, level_state(e) == LevelState::Active ? "active" : "not active");
        frames(3);
    };
    LevelTransition cut;
    cut.fade_out = cut.fade_in = 0.0f;
    KTable* pieces = engine_ktable(e, "level3.piece");
    KTable* lights = engine_ktable(e, "level3.light");

    // ---- the first level ---------------------------------------------------------------------
    g = Seen{};
    KV_CHECK(c, level3_entities(e).len == 0 && !level3_view(e) && level3_root(e).is_null());
    KV_CHECK(c, level_request(e, "cellar", cut));
    until_built(1);
    KV_CHECK(c, level_state(e) == LevelState::Active && g.builds == 1 && !g.root.is_null() && level3_root(e) == g.root);
    const Level3Asset* la = level3_asset(e, level_map(e));
    KV_CHECK(c, la && la->state == AssetState::Ready && la->lok.pieces.len == 4 && la->generation == 0);
    // Three slabs drawn (the fourth piece's node has nothing to draw), where the file has them.
    KV_CHECK(c, level3_stats(e)->pieces == 3 && pieces->live() == 3 && level3_stats(e)->lights == 1 && lights->live() == 1);
    const Transform3* second = pieces->get<Transform3>(pieces->handle_at(1));
    KV_CHECK(c, second && second->position == (point3{2, 0, 0}) && second->scale == (vec3{2, 2, 2}));
    const Light3* torch = lights->get<Light3>(lights->handle_at(0));
    KV_CHECK(c, torch && torch->candela == 30.0f && torch->range == 6.0f && lights->get<Transform3>(lights->handle_at(0))->position.y == 2.0f);
    // The static world is collision3's now, owned by the root: the floor is under the probe.
    KV_CHECK(c, level3_stats(e)->static_id != 0 && collision3_static_count(e) == 1);
    KV_CHECK(c, g.down.hit && g.down.world && nearly(g.down.t, 5.0f) && g.down.surface == 7);
    // The entities are the game's: by name, class, placement and property.
    KV_CHECK(c, g.entities == 1 && !strcmp(g.first_class, "player_start"));
    const LokEntity* start = level3_entity_find(e, "start");
    KV_CHECK(c, start && !level3_entity_find(e, "nowhere") && !strcmp(level3_entity_name(e, *start), "start"));
    if (start) {
        KV_CHECK(c, level3_entity_placement(*start).position == (point3{1, 0, 2}));
        KV_CHECK(c, lok_float(level3_property(e, *start, "facing")) == 90.0f && !level3_property(e, *start, "nope"));
    }
    KV_CHECK(c, level3_view(e) && level3_view(e)->agent.radius == 0.3f);

    // ---- another level: the first one's rows and static world are gone ------------------------------
    Handle old_root = g.root;
    KV_CHECK(c, level_request(e, "attic", cut));
    until_built(2);
    KV_CHECK(c, g.builds == 2 && g.root != old_root && pieces->live() == 5 && lights->live() == 1 && collision3_static_count(e) == 1);
    KV_CHECK(c, !g.down.hit); // the attic's floor is at y = 10: the probe looks down from 5 and finds nothing, the cellar's floor gone
    const Transform3* first = pieces->live() ? pieces->get<Transform3>(pieces->handle_at(0)) : nullptr;
    KV_CHECK(c, first && first->position.y == 10.0f); // no row when the build never came: a failure, not a crash

    // ---- its file read again: the level again, and the build says so --------------------------------
    bytes.clear();
    make_level(bytes, 2, 3.0f);
    KV_CHECK(c, write_file(dir, "attic.lok", bytes));
    KV_CHECK(c, asset_reload(e, "level3_test/attic.lok") >= 1);
    until_built(3);
    KV_CHECK(c, g.builds == 3 && !strcmp(g.entry, "reload") && level3_stats(e)->reloads == 1);
    KV_CHECK(c, pieces->live() == 2 && collision3_static_count(e) == 1 && g.down.hit && nearly(g.down.t, 2.0f, 1e-4f));

    bytes.free();
    engine_shutdown(e);
    io_remove_tree(scratch.c_str());
}
