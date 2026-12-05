// audio3 (korvid/audio3/audio3.h): the table of sounds at a place, and the system that
// turns where each is into its voice's volume and pan.
#include "korvid/audio3/module.h"
#include "korvid/audio3/audio3.h"
#include "korvid/core/array.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/profile.h"
#include "korvid/math/scalar.h"
#include "korvid/scene3/transform3.h"
#include <string.h>

namespace kv {

namespace {

struct Row {
    u64        id = 0;      // the handle audio3_play gave
    Sound3Play play;
    Handle     voice;       // audio's, once started
    point3     world;       // where it is, as last resolved
    f32        volume = 0.0f, pan = 0.0f; // what the voice was last given
    bool       started = false;
};

// A voice asked of audio since the last extract: audio would make one start of a second
// play of the same sound on the same bus.
struct Start { Handle sound; u64 id; u8 bus; bool loop; };

enum class Op : u8 { Play, Stop, Move, Set };
struct Request {
    Op         op;
    Handle     id;
    Sound3Play play;
    point3     at;
    f32        volume, pitch;
};

struct Audio3State {
    Listener3    listener;
    Array<Row>   rows;
    Array<Start> starts;
    Array<u32>   reserved; // by unit (0: outside the schedule): the handles it has given
    u32          sounds_id = 0; // "audio3.sounds"
    u16          kind = 0;
    Audio3Stats  stats;
};

Audio3State* state(Engine& e) { return engine_module_state_as<Audio3State>(e, "audio3"); }

Row* row_of(Audio3State& s, u64 id) {
    for (Row& r : s.rows) if (r.id == id) return &r;
    return nullptr;
}
void* sound_resolve(kv_handle h, void* ctx) { return row_of(*(Audio3State*)ctx, h); }
int sound_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    Row* r = row_of(*(Audio3State*)ctx, h);
    if (!r) return format(out, cap, "finished");
    return format(out, cap, "%s at %.1f %.1f %.1f", r->started ? "playing" : "waiting", (double)r->world.x, (double)r->world.y, (double)r->world.z);
}

const Transform3* transform_of(Engine& e, Handle h) {
    if (h.is_null()) return nullptr;
    KTable* t = engine_ktable_of(e, h);
    return t && t->valid(h) ? t->get<Transform3>(h) : nullptr;
}

// The listener as it stands: its position from what it follows, when that lives.
Listener3 listener_now(Engine& e, Audio3State& s) {
    if (const Transform3* t = transform_of(e, s.listener.follow)) s.listener.position = t->position;
    return s.listener;
}

// Where the sound is, into r.world. False when its entity is gone.
bool place(Engine& e, Row& r) {
    if (r.play.entity.is_null()) { r.world = r.play.at; return true; }
    const Transform3* t = transform_of(e, r.play.entity);
    if (!t) return false;
    r.world = t->position + as_vec(r.play.at);
    return true;
}

void hear(const Listener3& l, const Row& r, f32* volume, f32* pan) {
    f32 d = length(r.world - l.position);
    *volume = r.play.volume * audio3_gain(d, r.play.min, r.play.max, r.play.rolloff);
    *pan = audio3_pan(l, r.world, r.play.min);
}

SoundPlay voice_play(const Row& r, f32 volume, f32 pan) {
    SoundPlay p;
    p.sound = r.play.sound; p.volume = volume; p.pitch = r.play.pitch; p.pan = pan; p.loop = r.play.loop;
    p.pause_with_sim = r.play.pause_with_sim; p.bus = r.play.bus; p.priority = r.play.priority;
    return p;
}

Start* start_of(Audio3State& s, const Sound3Play& p) {
    if (p.sound.is_null()) return nullptr; // audio merges nothing into no sound
    for (Start& st : s.starts)
        if (st.sound == p.sound && st.bus == (u8)p.bus && st.loop == p.loop) return &st;
    return nullptr;
}

void remove_row(Audio3State& s, u64 id) {
    u32 w = 0;
    for (u32 i = 0; i < s.rows.len; ++i)
        if (s.rows[i].id != id) { if (w != i) s.rows[w] = s.rows[i]; ++w; }
    s.rows.len = w;
}

// A play, at the boundary or from outside: the voice starts now with the volume and pan
// of where it is, unless its sound has started once already since the last extract.
void play_now(Engine& e, Audio3State& s, Handle id, const Sound3Play& play) {
    Row r;
    r.id = id.bits; r.play = play;
    if (r.play.min < 0.01f) r.play.min = 0.01f;
    if (r.play.max < r.play.min) r.play.max = r.play.min;
    if (!place(e, r)) {
        if (play.stop_with_entity) { ++s.stats.dropped; return; }
        r.play.entity = Handle{}; r.world = play.at;
    }
    Listener3 l = listener_now(e, s);
    f32 volume, pan;
    hear(l, r, &volume, &pan);
    if (Start* st = start_of(s, play)) {
        if (play.loop) { // waits its tick (audio3.update)
            if (s.rows.len >= k_audio3_max_sounds) { ++s.stats.dropped; return; }
            s.rows.push(r);
            return;
        }
        // One start a tick for a sound that does not loop: the louder one's.
        ++s.stats.merged;
        Row* first = row_of(s, st->id);
        if (!first || first->volume >= volume) return;
        first->play = r.play; first->world = r.world; first->volume = volume; first->pan = pan;
        audio_set(e, first->voice, volume, r.play.pitch, pan);
        return;
    }
    if (s.rows.len >= k_audio3_max_sounds) { ++s.stats.dropped; return; }
    r.voice = audio_play(e, voice_play(r, volume, pan));
    if (r.voice.is_null()) { ++s.stats.dropped; return; }
    r.started = true; r.volume = volume; r.pan = pan;
    ++s.stats.started;
    s.rows.push(r);
    if (!play.sound.is_null()) s.starts.push(Start{play.sound, r.id, (u8)play.bus, play.loop});
}

void stop_now(Engine& e, Audio3State& s, Handle id) {
    Row* r = row_of(s, id.bits);
    if (!r) return;
    if (r->started) audio_stop(e, r->voice);
    remove_row(s, id.bits);
}

void audio3_apply(Engine& e, const void* record, u32 size) {
    Audio3State* s = state(e);
    if (!s || size != sizeof(Request)) return;
    Request q;
    memcpy(&q, record, sizeof q);
    switch (q.op) {
    case Op::Play: play_now(e, *s, q.id, q.play); break;
    case Op::Stop: stop_now(e, *s, q.id); break;
    case Op::Move: if (Row* r = row_of(*s, q.id.bits)) r->play.at = q.at; break;
    case Op::Set:  if (Row* r = row_of(*s, q.id.bits)) { r->play.volume = q.volume; r->play.pitch = q.pitch; } break;
    }
}

// Phase Sim, after everything that moves a Transform3: each sound where it is now, heard
// from where the listener is now; the loops that waited start, one of a sound a tick; the
// sounds whose voices are done leave the table.
void audio3_update(TickContext& ctx) {
    KV_ZONE("audio3.update");
    Audio3State& s = ctx.state_as<Audio3State>();
    Engine& e = *ctx.engine;
    Listener3 l = listener_now(e, s);
    u32 w = 0;
    for (u32 i = 0; i < s.rows.len; ++i) {
        Row r = s.rows[i];
        if (!place(e, r)) {
            if (r.play.stop_with_entity) {
                if (r.started) audio_stop(ctx, r.voice);
                continue;
            }
            r.play.entity = Handle{}; r.play.at = r.world; // it stays where the entity last was
        }
        f32 volume, pan;
        hear(l, r, &volume, &pan);
        if (!r.started) {
            if (!start_of(s, r.play)) {
                r.voice = audio_play(ctx, voice_play(r, volume, pan));
                if (r.voice.is_null()) { ++s.stats.dropped; continue; }
                r.started = true; r.volume = volume; r.pan = pan;
                ++s.stats.started;
                s.starts.push(Start{r.play.sound, r.id, (u8)r.play.bus, r.play.loop});
            }
        } else if (!audio_voice_live(ctx, r.voice)) {
            continue; // it ran out, or a louder sound took its voice
        } else if (fabs(volume - r.volume) > 1.0f / 1024.0f || fabs(pan - r.pan) > 1.0f / 1024.0f) {
            audio_set(ctx, r.voice, volume, r.play.pitch, pan);
            r.volume = volume; r.pan = pan;
        }
        s.rows[w++] = r;
    }
    s.rows.len = w;
}

// Phase PostSim, after audio's extract: the plays so far have started, and the next of a
// sound is a start of its own.
void audio3_tick(TickContext& ctx) { ctx.state_as<Audio3State>().starts.len = 0; }

bool audio3_startup(Engine& e, ModuleInstance& self) {
    Audio3State* s = arena_push<Audio3State>(self.arena);
    if (!s) return false;
    s->rows.alloc = s->starts.alloc = s->reserved.alloc = &self.general;
    s->rows.reserve(k_audio3_max_sounds);
    s->reserved.resize_fill(e.units + 1, 0);
    kv_handle_kind_desc desc{};
    desc.name = "audio3.sound"; desc.type_key = type_key<Row>(); desc.ctx = s;
    desc.resolve = sound_resolve; desc.describe = sound_describe; desc.flags = KV_HANDLE_GENERATIONAL;
    s->kind = handle_kind_register(desc);
    if (!s->kind) return false;
    self.set_state(s);
    if (!engine_publish(e, self, ".listener", &s->listener) || !engine_publish(e, self, ".sounds", s)) return false;
    s->sounds_id = engine_resource_id(e, "audio3.sounds");
    return true;
}

void audio3_shutdown(Engine& e, ModuleInstance& self) {
    Audio3State* s = self.state_as<Audio3State>();
    if (!s) return;
    for (const Row& r : s->rows) if (r.started) audio_stop(e, r.voice);
    kv_handle_kind_unregister(s->kind);
    s->rows.free();
    s->starts.free();
    s->reserved.free();
}

constinit const ResourceDesc k_resources[] = {{".listener"}, {".sounds", audio3_apply}};
constinit const SystemDesc   k_systems[]   = {
    {.name = ".update", .phase = Phase::Sim, .fn = audio3_update, .reads = ".listener, *[Transform3].Transform3",
     .writes = ".sounds", .appends = "audio.commands"},
    {.name = ".tick", .phase = Phase::PostSim, .fn = audio3_tick, .writes = ".sounds", .after = "audio.extract", .runs = RunWhen::Always},
};

Handle reserve(Audio3State& s, u32 unit) {
    u32 n = ++s.reserved[unit] & 0xFFFFFu; // the unit's own counter: no one else touches it
    return Handle::make(s.kind, n ? n : 1, unit);
}

bool request(TickContext& ctx, Audio3State* s, const Request& q) {
    return s && ctx.may_append(s->sounds_id) && ctx.append(s->sounds_id, q);
}

} // namespace

KV_MODULE_DEFINE(audio3_module) = {
    .name      = "audio3",
    .resources = k_resources,
    .systems   = k_systems,
    .startup   = audio3_startup,
    .shutdown  = audio3_shutdown,
    .memory    = {.reserve = 64 * 1024},
};

Listener3* audio3_listener(Engine& e) {
    Audio3State* s = state(e);
    return s ? &s->listener : nullptr;
}

Handle audio3_play(TickContext& ctx, const Sound3Play& play) {
    Audio3State* s = state(*ctx.engine);
    if (!s || !ctx.may_append(s->sounds_id)) return Handle{};
    Request q{};
    q.op = Op::Play; q.id = reserve(*s, ctx.system ? ctx.system->unit : 0); q.play = play;
    return ctx.append(s->sounds_id, q) ? q.id : Handle{};
}
void audio3_stop(TickContext& ctx, Handle sound) {
    Request q{};
    q.op = Op::Stop; q.id = sound;
    request(ctx, state(*ctx.engine), q);
}
void audio3_move(TickContext& ctx, Handle sound, point3 at) {
    Request q{};
    q.op = Op::Move; q.id = sound; q.at = at;
    request(ctx, state(*ctx.engine), q);
}
void audio3_set(TickContext& ctx, Handle sound, f32 volume, f32 pitch) {
    Request q{};
    q.op = Op::Set; q.id = sound; q.volume = volume; q.pitch = pitch;
    request(ctx, state(*ctx.engine), q);
}

Handle audio3_play(Engine& e, const Sound3Play& play) {
    Audio3State* s = state(e);
    if (!s) return Handle{};
    Handle id = reserve(*s, 0);
    play_now(e, *s, id, play);
    return id;
}
void audio3_stop(Engine& e, Handle sound) {
    if (Audio3State* s = state(e)) stop_now(e, *s, sound);
}

f32 audio3_gain(f32 distance, f32 min, f32 max, f32 rolloff) {
    if (min < 0.01f) min = 0.01f;
    if (distance <= min) return 1.0f;
    if (distance >= max) return 0.0f;
    f32 g = min / (min + rolloff * (distance - min));
    f32 far = min / (min + rolloff * (max - min));
    return far < 1.0f ? (g - far) / (1.0f - far) : 0.0f; // rolloff 0: full to max, then nothing
}

f32 audio3_pan(const Listener3& listener, point3 at, f32 min) {
    vec3 to = at - listener.position;
    f32 d = length(to);
    if (d < 1e-5f) return 0.0f;
    f32 pan = dot(to, rotate(listener.rotation, vec3{1, 0, 0})) / d;
    if (min > 0.0f && d < min) pan *= d / min;
    return pan < -1.0f ? -1.0f : pan > 1.0f ? 1.0f : pan;
}

Audio3Stats audio3_stats(Engine& e) {
    Audio3State* s = state(e);
    if (!s) return Audio3Stats{};
    Audio3Stats st = s->stats;
    st.sounds = s->rows.len;
    for (const Row& r : s->rows) st.waiting += r.started ? 0 : 1;
    return st;
}

bool audio3_heard(Engine& e, Handle sound, f32* volume, f32* pan) {
    Audio3State* s = state(e);
    Row* r = s ? row_of(*s, sound.bits) : nullptr;
    if (!r) return false;
    if (volume) *volume = r->volume;
    if (pan) *pan = r->pan;
    return true;
}

} // namespace kv
