// anim3: clips sampled (step and linear), blended and composed on a model of four nodes in a
// chain, to the numbers worked out by hand; times wrapped and held; the bits of a run of
// poses held to Linux's; and in an engine, the model loaded as an asset: the advance, a pose,
// a socket that follows the hand through a fade, and a clip that does not loop said finished
// once.
#include "korvid/anim3/module.h"
#include "korvid/asset/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/hash.h"
#include "korvid/core/ktable.h"
#include "korvid/core/log.h"
#include "korvid/core/time.h"
#include "korvid/mesh3/module.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include "korvid/model3/model3.h"
#include "korvid/model3/module.h"
#include "korvid/mok/mok.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/scene/module.h"
#include "korvid/scene/parent.h"
#include "korvid/scene3/module.h"
#include "korvid/scene3/transform3.h"
#include "korvid/sprite/module.h"
#include <string.h>

namespace {

using namespace kv;

bool near3(point3 a, point3 b, f32 eps = 1e-4f) { return length(a - b) < eps; }

// root, shoulder 1 up, elbow 1 up from it, hand 1 up from that. Two clips: "swing" turns the
// elbow from rest to a quarter about +z over a second, linearly; "lift" steps the shoulder
// up half a meter at 0.5 s, and lasts 0.5 s.
void arm(Array<u8>& out) {
    MokWriter w;
    w.init(mem_general());
    const char* names[4] = {"root", "shoulder", "elbow", "hand"};
    for (u32 i = 0; i < 4; ++i) {
        MokNode n{};
        n.name = w.add_string(names[i]); n.parent = i ? i - 1 : kMokNone; n.mesh = kMokNone; n.extras = kMokNone;
        n.translation[1] = i ? 1.0f : 0.0f; n.rotation[3] = 1; n.scale[0] = n.scale[1] = n.scale[2] = 1;
        w.nodes.push(n);
    }
    w.roots.push(0);
    auto track = [&](u32 node, MokChannel ch, MokInterp in, const f32* times, const f32* values, u32 keys) {
        MokTrack t{};
        t.node = node; t.node_name = w.add_string(names[node]); t.channel = (u32)ch; t.interp = (u32)in;
        t.first_key = w.key_times.len; t.key_count = keys; t.first_value = w.key_values.len;
        u32 width = ch == MokChannel::Rotation ? 4 : 3;
        for (u32 k = 0; k < keys; ++k) w.key_times.push(times[k]);
        for (u32 k = 0; k < keys * width; ++k) w.key_values.push(values[k]);
        w.tracks.push(t);
    };
    const f32 st[2] = {0.0f, 1.0f};
    const f32 sv[8] = {0, 0, 0, 1, 0, 0, 0.70710678f, 0.70710678f};
    track(2, MokChannel::Rotation, MokInterp::Linear, st, sv, 2);
    w.clips.push(MokClip{w.add_string("swing"), 1.0f, 0, 1});
    const f32 lt[2] = {0.0f, 0.5f};
    const f32 lv[6] = {0, 1, 0, 0, 1.5f, 0};
    track(1, MokChannel::Translation, MokInterp::Step, lt, lv, 2);
    w.clips.push(MokClip{w.add_string("lift"), 0.5f, 1, 1});
    w.write(out);
    w.free();
}

// A file of clips and no mesh: a skeleton named as the arm's but in another order, with a
// tail the arm has not, and one clip, "swing" again, on the elbow (by name) and the tail.
void library(Array<u8>& out) {
    MokWriter w;
    w.init(mem_general());
    const char* names[5] = {"tail", "hand", "elbow", "shoulder", "root"};
    const u32 parents[5] = {4, 2, 3, 4, kMokNone};
    for (u32 i = 0; i < 5; ++i) {
        MokNode n{};
        n.name = w.add_string(names[i]); n.parent = parents[i]; n.mesh = kMokNone; n.extras = kMokNone;
        n.translation[1] = i == 4 ? 0.0f : 1.0f; n.rotation[3] = 1; n.scale[0] = n.scale[1] = n.scale[2] = 1;
        w.nodes.push(n);
    }
    w.roots.push(4);
    const f32 st[2] = {0.0f, 1.0f};
    const f32 sv[8] = {0, 0, 0, 1, 0, 0, 0.70710678f, 0.70710678f};
    const u32 moved[2] = {2, 0};
    for (u32 node : moved) {
        MokTrack t{};
        t.node = node; t.node_name = w.add_string(names[node]); t.channel = (u32)MokChannel::Rotation; t.interp = (u32)MokInterp::Linear;
        t.first_key = w.key_times.len; t.key_count = 2; t.first_value = w.key_values.len;
        for (f32 x : st) w.key_times.push(x);
        for (f32 x : sv) w.key_values.push(x);
        w.tracks.push(t);
    }
    w.clips.push(MokClip{w.add_string("swing"), 1.0f, 0, 2});
    w.write(out);
    w.free();
}

constinit const KTableDesc k_ktables[] = {
    {.name = ".hero", .components = "Transform3, Animator3, Pose3", .capacity = 4},
    {.name = ".sword", .components = "Transform3, Local3, Parent, Socket3", .capacity = 4},
};
constinit u32 g_finished = 0;
void on_finished(TickContext&, Span<const Anim3Finished> f) { g_finished += f.len; }
constinit const HandlerDesc k_handlers[] = {{.name = ".finished", KV_ON(Anim3Finished, on_finished), .phase = Phase::PostSim}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables, .handlers = k_handlers};

// A skeleton the size of Mixamo's: 65 joints, five limbs of thirteen from one root, and two
// clips of 30 keys a joint (a rotation and a translation track each), for the numbers.
void big(Array<u8>& out) {
    MokWriter w;
    w.init(mem_general());
    for (u32 i = 0; i < 65; ++i) {
        MokNode n{};
        char name[16];
        format(name, sizeof name, "j%u", i);
        n.name = w.add_string(name); n.mesh = kMokNone; n.extras = kMokNone;
        n.parent = i == 0 ? kMokNone : (i - 1) % 13 == 0 ? 0 : i - 1;
        n.translation[1] = i ? 0.1f : 0.0f; n.rotation[3] = 1; n.scale[0] = n.scale[1] = n.scale[2] = 1;
        w.nodes.push(n);
    }
    w.roots.push(0);
    for (u32 clip = 0; clip < 2; ++clip) {
        u32 first = w.tracks.len;
        for (u32 j = 0; j < 65; ++j)
            for (u32 ch = 0; ch < 2; ++ch) {
                MokTrack t{};
                t.node = j; t.node_name = w.nodes[j].name; t.channel = ch ? (u32)MokChannel::Translation : (u32)MokChannel::Rotation; t.interp = (u32)MokInterp::Linear;
                t.first_key = w.key_times.len; t.key_count = 30; t.first_value = w.key_values.len;
                for (u32 k = 0; k < 30; ++k) {
                    w.key_times.push((f32)k / 30.0f);
                    f32 a = 0.02f * (f32)(k + j + clip);
                    if (ch) { w.key_values.push(0.0f); w.key_values.push(0.1f + 0.001f * a); w.key_values.push(0.0f); }
                    else { quat q = quat_axis_angle(vec3{0, 0, 1}, a); w.key_values.push(q.x); w.key_values.push(q.y); w.key_values.push(q.z); w.key_values.push(q.w); }
                }
                w.tracks.push(t);
            }
        w.clips.push(MokClip{w.add_string(clip ? "b" : "a"), 29.0f / 30.0f, first, w.tracks.len - first});
    }
    w.write(out);
    w.free();
}

} // namespace

void test_anim3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("anim3: sampling");
    Array<u8> file;
    file.alloc = mem_general();
    arm(file);
    u8* bytes = (u8*)alloc_in(mem_general(), file.len, 16);
    KV_TEST_HAVE(bytes);
    memcpy(bytes, file.data, file.len);
    Model3 m;
    const char* why = nullptr;
    KV_CHECK(c, model3_build(nullptr, bytes, file.len, nullptr, nullptr, m, &why));
    KV_CHECK(c, m.clips.len == 2 && m.tracks.len == 2 && model3_clip_find(m, name_intern("lift")) == 1 && model3_node_find(m, name_intern("hand")) == 3);
    Placement3 locals[4], scratch[4];
    // At rest the hand is 3 up.
    anim3_rest(m, locals);
    KV_CHECK(c, near3(anim3_model_space(m, locals, 3).position, point3{0, 3, 0}));
    // Swing at 0.5 s: the elbow at an eighth of a turn, so the hand is left of it and up.
    anim3_sample(m, 0, 0.5f, locals);
    const f32 r = 0.70710678f;
    KV_CHECK(c, near3(anim3_model_space(m, locals, 3).position, point3{-r, 2 + r, 0}));
    KV_CHECK(c, near3(anim3_model_space(m, locals, 2).position, point3{0, 2, 0}));
    // Past its end it holds its last key: the hand straight left of the elbow.
    anim3_sample(m, 0, 5.0f, locals);
    KV_CHECK(c, near3(anim3_model_space(m, locals, 3).position, point3{-1, 2, 0}));
    // Lift steps: before 0.5 s the first key, at it the second.
    anim3_rest(m, locals);
    anim3_sample(m, 1, 0.49f, locals);
    KV_CHECK(c, near3(locals[1].position, point3{0, 1, 0}));
    anim3_sample(m, 1, 0.5f, locals);
    KV_CHECK(c, near3(locals[1].position, point3{0, 1.5f, 0}));
    // A fade halfway from swing at 1 s (hand left) to lift at 0.5 s (arm straight, raised): the
    // shoulder halfway up, the elbow at an eighth turn.
    Animator3 a = animator3_of(Handle{});
    anim3_play(a, 0, 0.0f);
    a.time = 1.0f;
    anim3_play(a, 1, 1.0f);
    KV_CHECK(c, a.from == 0 && a.from_time == 1.0f && a.clip == 1 && a.time == 0.0f);
    a.time = 0.5f; a.fade_at = 0.5f;
    anim3_locals(m, a, locals, scratch);
    KV_CHECK(c, near3(locals[1].position, point3{0, 1.25f, 0}) && near3(anim3_model_space(m, locals, 3).position, point3{-r, 2.25f + r, 0}));
    // Clips from another file, bound by name: the library's elbow track is the arm's node 2,
    // its tail none; sampled on the arm, it is the arm's own swing.
    {
        Array<u8> lf;
        lf.alloc = mem_general();
        library(lf);
        u8* lb = (u8*)alloc_in(mem_general(), lf.len, 16);
        KV_TEST_HAVE(lb);
        memcpy(lb, lf.data, lf.len);
        Model3 lib;
        KV_CHECK(c, model3_build(nullptr, lb, lf.len, nullptr, nullptr, lib, &why) && lib.tracks.len == 2);
        u32 bind[2];
        anim3_bind(m, lib, bind);
        KV_CHECK(c, bind[0] == 2 && bind[1] == kAnim3None && anim3_bound_count(bind, 2) == 1);
        Placement3 own[4];
        anim3_rest(m, own);
        anim3_sample(m, 0, 0.5f, own);
        anim3_rest(m, locals);
        anim3_sample_bound(m, lib, bind, 0, 0.5f, locals);
        bool same = true;
        for (u32 n = 0; n < 4; ++n) same = same && near3(locals[n].position, own[n].position) && nearly(dot(locals[n].rotation, own[n].rotation), 1.0f);
        KV_CHECK(c, same);
        model3_free(nullptr, lib);
        free_in(mem_general(), lb, lf.len);
        lf.free();
    }
    // Times: wrapped when looping, held and said when not.
    bool ended = false;
    KV_CHECK(c, nearly(anim3_advance_time(0.9f, 0.25f, 1.0f, true, &ended), 0.15f) && !ended);
    KV_CHECK(c, anim3_advance_time(0.4f, 0.25f, 0.5f, false, &ended) == 0.5f && ended);
    // The bits: a run of a fade sampled 240 times, every placement's bits hashed; the same
    // on every build and platform (the constant was taken on Linux).
    u64 h = 0xcbf29ce484222325ull;
    bool same_bits = true;
    for (u32 i = 0; i < 240; ++i) {
        Animator3 b = animator3_of(Handle{});
        anim3_play(b, 0, 0.0f);
        b.time = (f32)i / 240.0f;
        anim3_play(b, 1, 0.75f, false);
        b.time = (f32)(i % 31) / 60.0f;
        b.fade_at = (f32)(i % 45) / 60.0f;
        anim3_locals(m, b, locals, scratch);
        Placement3 all[4];
        anim3_model_spaces(m, locals, all);
        for (u32 n = 0; n < 4; ++n) {
            Placement3 p = anim3_model_space(m, locals, n);
            same_bits = same_bits && !memcmp(&p, &all[n], sizeof p); // all at once is node by node, to the bit
            const f32 f[10] = {p.position.x, p.position.y, p.position.z, p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w, p.scale.x, p.scale.y, p.scale.z};
            h = h * 1099511628211ull ^ hash_bytes(f, sizeof f);
        }
    }
    KV_CHECK(c, same_bits);
    const u64 want = 0x47d05db629e6f32aull;
    if (h != want) print_err("anim3: the poses hash to 0x%016llxull, not 0x%016llxull\n", (unsigned long long)h, (unsigned long long)want);
    KV_CHECK(c, h == want);

    // The numbers: a thousand poses of a 65-joint skeleton, mid-fade (two clips sampled and
    // blended, a hand's chain composed), as anim3.pose does a row. Logged, not checked.
    {
        Array<u8> bf;
        bf.alloc = mem_general();
        big(bf);
        u8* bb = (u8*)alloc_in(mem_general(), bf.len, 16);
        KV_TEST_HAVE(bb);
        memcpy(bb, bf.data, bf.len);
        Model3 bm;
        KV_CHECK(c, model3_build(nullptr, bb, bf.len, nullptr, nullptr, bm, &why) && bm.nodes.len == 65);
        Placement3 bl[65], bs[65];
        f64 t0 = time_now();
        f32 sink = 0.0f;
        for (u32 i = 0; i < 1000; ++i) {
            Animator3 b = animator3_of(Handle{});
            anim3_play(b, 0, 0.0f);
            b.time = (f32)(i % 29) / 30.0f;
            anim3_play(b, 1, 0.5f);
            b.time = (f32)(i % 17) / 30.0f; b.fade_at = 0.25f;
            anim3_locals(bm, b, bl, bs);
            sink += anim3_model_space(bm, bl, 13).position.y;
        }
        f64 ms = (time_now() - t0) * 1000.0;
        KV_INFO("test", "anim3: 1,000 poses of 65 joints mid-fade (two clips of 130 tracks of 30 keys), a hand placed: %.2f ms (%.4f)", ms, sink);
        model3_free(nullptr, bm);
        free_in(mem_general(), bb, bf.len);
        bf.free();
    }

    c.begin("anim3: the module");
    const ModuleDesc* const list[] = {&platform_module, &asset_module, &sprite_module, &scene_module, &scene3_module, &mesh3_module, &model3_module, &anim3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    u64 tick = 0;
    auto run = [&](u32 n = 1) { for (u32 i = 0; i < n; ++i) { platform_io(e)->pump(); e.phases.run_tick(e, e.events, 1.0 / 60.0, tick++); } };
    LocalPath scratch_dir;
    KV_CHECK(c, io_make_temp_dir("korvid-anim3-test", scratch_dir) && platform_io(e)->mount_dir(scratch_dir.c_str()));
    char dir[512], path[600];
    format(dir, sizeof dir, "%s/anim3_test", scratch_dir.c_str());
    io_make_dirs(dir);
    format(path, sizeof path, "%s/arm.mok", dir);
    KV_CHECK(c, io_write_file(path, file.data, file.len));
    Array<u8> libfile;
    libfile.alloc = mem_general();
    library(libfile);
    format(path, sizeof path, "%s/moves.mok", dir);
    KV_CHECK(c, io_write_file(path, libfile.data, libfile.len));
    Handle model = model3_load(e, "anim3_test/arm.mok");
    Handle moves = model3_load(e, "anim3_test/moves.mok");
    // model3 builds in Frame: a frame's cycle as well as a tick, until it is in.
    auto pending = [&](Handle which) { return model3_asset(e, which) && model3_asset(e, which)->state == Model3State::Pending; };
    for (u32 i = 0; i < 2000 && (pending(model) || pending(moves)); ++i) {
        run();
        e.phases.run_cycle(e, e.events, Phase::Frame, 1.0 / 60.0);
        time_sleep(0.001);
    }
    const Model3Asset* ma = model3_asset(e, model);
    KV_CHECK(c, ma && ma->state == Model3State::Ready);
    KTable* heroes = engine_ktable(e, "t.hero");
    KTable* swords = engine_ktable(e, "t.sword");
    if (ma && ma->state == Model3State::Ready && heroes && swords) {
        Animator3 an = animator3_of(model);
        anim3_play(an, 0, 0.0f);
        const Name hand[1] = {name_intern("hand")};
        Handle hero = heroes->spawn(transform3_at(point3{10, 0, 0}), an, pose3_of(ma->model, Span<const Name>(hand, 1)));
        Parent on;
        on.parent = hero;
        Handle sword = swords->spawn(Transform3{}, Local3{}, on, socket3_of(hero, 0, placement3_at(point3{0, 0.5f, 0})));
        // A second arm playing the library's swing, bound by name.
        Animator3 bound = animator3_of(model, moves);
        anim3_play(bound, 0, 0.0f);
        Handle other = heroes->spawn(transform3_at(point3{-10, 0, 0}), bound, pose3_of(ma->model, Span<const Name>(hand, 1)));
        // Half a second in: the pose's hand, and the sword half a meter along the hand's up.
        run(30);
        const Animator3* at = heroes->get<Animator3>(hero);
        const Pose3* pose = heroes->get<Pose3>(hero);
        KV_CHECK(c, at && nearly(at->time, 0.5f, 1e-4f) && pose && pose->count == 1 && pose->node[0] == 3);
        KV_CHECK(c, pose && near3(pose->position[0], point3{-r, 2 + r, 0}));
        const Pose3* bp = heroes->get<Pose3>(other);
        KV_CHECK(c, bp && near3(bp->position[0], point3{-r, 2 + r, 0})); // the library's swing, on the arm
        const Transform3* st = swords->get<Transform3>(sword);
        KV_CHECK(c, st && near3(st->position, point3{10 - r - 0.5f * r, 2 + r + 0.5f * r, 0}, 1e-3f));
        // A fade to lift, not looping: the sword follows the hand through it; lift ends once.
        Animator3* w = heroes->get<Animator3>(hero);
        if (w) anim3_play(*w, 1, 0.25f, false);
        g_finished = 0;
        run(10);
        pose = heroes->get<Pose3>(hero);
        st = swords->get<Transform3>(sword);
        bool follows = pose && st && near3(st->position, point3{10, 0, 0} + as_vec(placement3_compose(pose->at(0), placement3_at(point3{0, 0.5f, 0})).position), 1e-3f);
        KV_CHECK(c, follows);
        run(40);
        KV_CHECK(c, g_finished == 1 && heroes->get<Animator3>(hero)->finished && heroes->get<Animator3>(hero)->from == kAnim3None);
        pose = heroes->get<Pose3>(hero);
        KV_CHECK(c, pose && near3(pose->position[0], point3{0, 3.5f, 0})); // lift's end, straight up, half a meter higher
    }
    engine_shutdown(e);
    libfile.free();
    io_remove_tree(scratch_dir.c_str());
    model3_free(nullptr, m);
    free_in(mem_general(), bytes, file.len);
    file.free();
}
