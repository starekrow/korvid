// audio3: the gain and the pan as arithmetic; then the module, on a machine's device or
// none. What a sound's voice is given is checked where it is decided (audio3_heard); a
// machine without a device finishes every voice at its first extract, so what happens to
// a sound over ticks is checked only where there is one.
#include "korvid/audio3/audio3.h"
#include "korvid/audio3/module.h"
#include "korvid/asset/module.h"
#include "korvid/asset/scope.h"
#include "korvid/asset/sound.h"
#include "korvid/audio/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/math/scalar.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/platform_audio/module.h"
#include "korvid/scene/module.h"
#include "korvid/scene3/module.h"
#include "korvid/scene3/transform3.h"
#include "korvid/sprite/module.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {{.name = ".thing", .components = "Transform3", .capacity = 16}};

struct Asked { Handle sound; bool ask; point3 at; Handle got; };
constinit Asked g_ask = {};
void sys_play(TickContext& ctx) {
    if (!g_ask.ask) return;
    g_ask.ask = false;
    Sound3Play p;
    p.sound = g_ask.sound; p.at = g_ask.at;
    g_ask.got = audio3_play(ctx, p);
}
constinit const SystemDesc k_systems[] = {{.name = ".play", .phase = Phase::Sim, .fn = sys_play, .appends = "audio3.sounds"}};
KV_MODULE_DEFINE(k_a3) = {.name = "a3", .ktables = k_ktables, .systems = k_systems};

// A 16-bit mono WAV of `frames` frames at 8 kHz.
bool write_wav(const char* path, u32 frames) {
    IoFileWriter f;
    if (!f.open(path)) return false;
    u32 data = frames * 2, riff = 36 + data, fmt_len = 16, rate = 8000, byte_rate = 16000;
    u16 pcm = 1, ch = 1, align = 2, bits = 16;
    f.write("RIFF", 4); f.write(&riff, 4); f.write("WAVEfmt ", 8);
    f.write(&fmt_len, 4); f.write(&pcm, 2); f.write(&ch, 2); f.write(&rate, 4);
    f.write(&byte_rate, 4); f.write(&align, 2); f.write(&bits, 2);
    f.write("data", 4); f.write(&data, 4);
    for (u32 i = 0; i < frames; ++i) { i16 v = (i16)((i % 40) * 50 - 1000); f.write(&v, 2); }
    return f.close();
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) { return fabs(a - b) <= eps; }

} // namespace

void test_audio3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("audio3: gain and pan");
    KV_CHECK(c, audio3_gain(0.0f, 1, 25, 1) == 1.0f && audio3_gain(1.0f, 1, 25, 1) == 1.0f);
    KV_CHECK(c, near(audio3_gain(2.0f, 1, 25, 1), (0.5f - 0.04f) / 0.96f)); // half at twice min, shifted to reach 0 at max
    KV_CHECK(c, audio3_gain(25.0f, 1, 25, 1) == 0.0f && audio3_gain(40.0f, 1, 25, 1) == 0.0f);
    KV_CHECK(c, near(audio3_gain(24.999f, 1, 25, 1), 0.0f, 1e-3f)); // no step at max
    for (f32 d = 0.0f; d < 26.0f; d += 0.25f) KV_CHECK(c, audio3_gain(d + 0.25f, 1, 25, 1) <= audio3_gain(d, 1, 25, 1));
    KV_CHECK(c, audio3_gain(5.0f, 1, 25, 3) < audio3_gain(5.0f, 1, 25, 1)); // a larger rolloff falls faster
    KV_CHECK(c, audio3_gain(20.0f, 1, 25, 0) == 0.0f || audio3_gain(20.0f, 1, 25, 0) == 1.0f);
    Listener3 l;
    KV_CHECK(c, near(audio3_pan(l, point3{3, 0, 0}, 1), 1.0f) && near(audio3_pan(l, point3{-3, 0, 0}, 1), -1.0f));
    KV_CHECK(c, near(audio3_pan(l, point3{0, 0, -5}, 1), 0.0f) && near(audio3_pan(l, point3{0, 7, 0}, 1), 0.0f));
    KV_CHECK(c, near(audio3_pan(l, point3{3, 0, -3}, 1), 0.70710678f));
    KV_CHECK(c, near(audio3_pan(l, point3{0.5f, 0, 0}, 1), 0.5f) && audio3_pan(l, point3{0, 0, 0}, 1) == 0.0f); // eased inside min
    l.position = point3{10, 0, 0};
    KV_CHECK(c, near(audio3_pan(l, point3{3, 0, 0}, 1), -1.0f));
    l.position = point3{};
    l.rotation = quat_axis_angle(vec3{0, 1, 0}, KV_PI * 0.5f); // turned a quarter left: its right is where ahead was
    KV_CHECK(c, near(audio3_pan(l, point3{0, 0, -3}, 1), 1.0f) && near(audio3_pan(l, point3{3, 0, 0}, 1), 0.0f));

    c.begin("audio3: the module");
    platform_audio_null_device(true);
    const ModuleDesc* const list[] = {&platform_module, &platform_audio_module, &asset_module, &sprite_module, &scene_module, &scene3_module,
                                      &audio_module,    &audio3_module,         &k_a3};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    u64 tick = 0;
    auto run = [&](u32 n = 1) { for (u32 i = 0; i < n; ++i) { platform_io(e)->pump(); e.phases.run_tick(e, e.events, 1.0 / 60.0, tick++); } };
    auto quiet = [&]() { for (u32 i = 0; i < 2000 && audio_stats(e).live_voices; ++i) { run(); time_sleep(0.001); } };
    bool device = audio_stats(e).device;
    KV_INFO("test", "audio3: %s", device ? "a device: sounds live over ticks" : "no device: every voice finishes at its first extract");

    LocalPath scratch;
    KV_CHECK(c, io_make_temp_dir("korvid-audio3-test", scratch) && platform_io(e)->mount_dir(scratch.c_str()));
    char dir[512], path[600];
    format(dir, sizeof dir, "%s/audio3_test", scratch.c_str());
    io_make_dirs(dir);
    format(path, sizeof path, "%s/hum.wav", dir);
    KV_CHECK(c, write_wav(path, 80000)); // ten seconds
    Handle hum = asset_load_sound(e, "audio3_test/hum.wav");
    for (u32 i = 0; i < 2000 && asset_sound(e, hum)->state == AssetState::Pending; ++i) { run(); time_sleep(0.001); }
    KV_CHECK(c, asset_sound(e, hum)->state == AssetState::Ready);

    Listener3* ear = audio3_listener(e);
    KV_CHECK(c, ear != nullptr);
    f32 v = 0, pan = 0;

    // A sound at a place: heard at once as the arithmetic has it.
    Sound3Play p;
    p.sound = hum; p.at = point3{2, 0, 0}; p.loop = true;
    Handle a = audio3_play(e, p);
    KV_CHECK(c, !a.is_null() && audio3_heard(e, a, &v, &pan) && near(v, audio3_gain(2, 1, 25, 1)) && near(pan, 1.0f));
    KV_CHECK(c, audio3_stats(e).sounds == 1 && audio3_stats(e).started == 1 && audio_stats(e).live_voices == 1);

    // A second loop of the same sound in the tick waits, and starts a tick on: audio would
    // have made the two one voice.
    p.at = point3{-4, 0, 0};
    Handle b = audio3_play(e, p);
    KV_CHECK(c, audio3_stats(e).sounds == 2 && audio3_stats(e).waiting == 1 && audio_stats(e).live_voices == 1);
    run();
    KV_CHECK(c, audio3_stats(e).started == 1); // still the tick it was asked in: the extract comes after the update
    run();
    KV_CHECK(c, audio3_stats(e).started == 2 && audio3_stats(e).waiting == 0 && audio_stats(e).merged == 0);
    if (device) {
        KV_CHECK(c, audio3_stats(e).sounds == 2 && audio_stats(e).live_voices == 2);
        KV_CHECK(c, audio3_heard(e, b, &v, &pan) && near(v, audio3_gain(4, 1, 25, 1)) && near(pan, -1.0f));
        // The listener moves: both follow at the next update.
        ear->position = point3{-4, 0, 3};
        run();
        KV_CHECK(c, audio3_heard(e, b, &v, &pan) && near(v, audio3_gain(3, 1, 25, 1)) && near(pan, 0.0f));
        KV_CHECK(c, audio3_heard(e, a, &v, &pan) && near(v, audio3_gain(sqrt(45.0f), 1, 25, 1)) && pan > 0.8f);
        ear->position = point3{};
        audio3_stop(e, a);
        audio3_stop(e, b);
        KV_CHECK(c, audio3_stats(e).sounds == 0 && !audio3_heard(e, a, &v, &pan));
        quiet(); // the device's thread says when a stopped voice is done: real time, not ticks
        KV_CHECK(c, audio_stats(e).live_voices == 0);
    } else {
        run();
        KV_CHECK(c, audio3_stats(e).sounds == 0); // their voices finished: they left the table
    }

    // Two that do not loop, of one sound, in one tick: one voice, the louder one's place.
    run(2);
    u32 started = audio3_stats(e).started;
    Sound3Play once;
    once.sound = hum; once.at = point3{0, 0, -10};
    Handle far = audio3_play(e, once);
    once.at = point3{3, 0, 0};
    Handle close = audio3_play(e, once);
    KV_CHECK(c, audio3_stats(e).started == started + 1 && audio3_stats(e).merged == 1 && audio3_stats(e).sounds == 1);
    KV_CHECK(c, audio3_heard(e, far, &v, &pan) && near(v, audio3_gain(3, 1, 25, 1)) && near(pan, 1.0f) && !audio3_heard(e, close, &v, &pan));
    once.at = point3{0, 0, -20}; // quieter: dropped
    audio3_play(e, once);
    KV_CHECK(c, audio3_stats(e).merged == 2 && audio3_heard(e, far, &v, &pan) && near(pan, 1.0f));
    audio3_stop(e, far);
    quiet();

    // On an entity: where it is, plus the offset; it follows, and stops when the entity dies.
    KTable* things = engine_ktable(e, "a3.thing");
    Handle thing = things->spawn(transform3_at(point3{0, 0, -6}));
    Sound3Play on;
    on.sound = hum; on.entity = thing; on.at = point3{0, 2, 0}; on.loop = true; on.min = 2; on.max = 30;
    Handle s = audio3_play(e, on);
    KV_CHECK(c, audio3_heard(e, s, &v, &pan) && near(v, audio3_gain(sqrt(40.0f), 2, 30, 1)) && near(pan, 0.0f));
    if (device) {
        things->get<Transform3>(thing)->position = point3{8, -2, 0};
        run();
        KV_CHECK(c, audio3_heard(e, s, &v, &pan) && near(v, audio3_gain(8, 2, 30, 1)) && near(pan, 1.0f));
        // The listener follows an entity too.
        Handle me = things->spawn(transform3_at(point3{8, 0, 5}));
        ear->follow = me;
        run();
        KV_CHECK(c, near(ear->position.z, 5.0f) && audio3_heard(e, s, &v, &pan) && near(v, audio3_gain(5, 2, 30, 1)) && near(pan, 0.0f));
        ear->follow = Handle{};
        ear->position = point3{};
        things->destroy(me);
        things->destroy(thing);
        run();
        KV_CHECK(c, audio3_stats(e).sounds == 0);
        quiet(); // the device's thread says when a stopped voice is done: real time, not ticks
        KV_CHECK(c, audio_stats(e).live_voices == 0);
    }
    // One asked on an entity already gone is dropped, unless it is to stay.
    u32 dropped = audio3_stats(e).dropped;
    things->destroy(thing);
    Handle gone = audio3_play(e, on);
    KV_CHECK(c, audio3_stats(e).dropped == dropped + 1 && !audio3_heard(e, gone, &v, &pan));
    on.stop_with_entity = false;
    Handle stays = audio3_play(e, on);
    KV_CHECK(c, audio3_heard(e, stays, &v, &pan) && near(v, audio3_gain(2, 2, 30, 1))); // at its offset, as a place
    audio3_stop(e, stays);
    quiet();

    // From a system: a request, applied at the boundary; the handle is good after it.
    g_ask = Asked{hum, true, point3{0, 0, 5}, Handle{}};
    run();
    KV_CHECK(c, !g_ask.got.is_null() && audio3_heard(e, g_ask.got, &v, &pan) && near(v, audio3_gain(5, 1, 25, 1)) && near(pan, 0.0f));
    run(3);
    KV_CHECK(c, device ? audio3_stats(e).sounds == 1 : audio3_stats(e).sounds == 0);

    asset_unref(e, hum);
    engine_shutdown(e);
    io_remove_tree(scratch.c_str());
}
