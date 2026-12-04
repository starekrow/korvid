// Korvid audio3: sounds at a place (3D slice 3). A listener, and sounds at a point or on
// an entity; each tick a sound's distance from the listener becomes its voice's volume and
// its direction the voice's pan, through audio's voices (korvid/audio/audio.h). Nothing
// else: no Doppler, no occlusion, no reverb.
//
//   Listener3* l = audio3_listener(e);  l->follow = player;  l->rotation = camera's;
//   Handle hum = audio3_play(ctx, Sound3Play{.sound = g.hum, .entity = lift, .max = 20, .loop = true});
//   audio3_play(ctx, Sound3Play{.sound = g.clank, .at = hit.point});
//
// The volume is 1 within `min` of the listener, falls as the inverse of the distance from
// there (faster for a larger `rolloff`), and is shifted so that it is exactly 0 at `max`.
// The pan is how far along the listener's right the sound lies, eased to the middle inside
// `min` so a sound passing through the listener does not jump from ear to ear.
//
// audio3_play and the calls on its handle are requests, applied at the next phase boundary
// in unit order, as audio's are: a system that makes them declares
// `appends = "audio3.sounds"`. The handle is audio3's own, good for the calls here, not
// for audio's.
//
// Sounds are not sim state: with no device every voice finishes at once, so nothing the
// sim does may depend on whether a sound is still playing.
#pragma once
#include "korvid/audio/audio.h"
#include "korvid/core/handle.h"
#include "korvid/math/quat.h"
#include "korvid/math/vec3.h"

namespace kv {

struct Engine;
struct TickContext;

// Where the sounds are heard from: the resource "audio3.listener". `follow`, when set and
// alive, gives the position each tick (and `position` is then where it last was); the
// rotation is always the one set here, since what hears and what looks need not be one
// thing: in a game seen from above the listener is at the player, turned as the camera is.
// Its right is rotation's +x.
struct Listener3 {
    point3 position;
    quat   rotation;
    Handle follow;
};

constexpr u32 k_audio3_max_sounds = 256;

struct Sound3Play {
    Handle   sound;                 // asset.sound: mono, or its two channels are weighted by the pan
    point3   at;                    // where; with `entity`, an offset from it in world axes
    Handle   entity;                // an entity with a Transform3 to follow, or null
    f32      volume  = 1.0f;        // at `min` and nearer
    f32      pitch   = 1.0f;
    f32      min     = 1.0f;        // meters: full volume within
    f32      max     = 25.0f;       // meters: silent from here out
    f32      rolloff = 1.0f;        // how fast it falls between: 1 halves it at twice `min`
    bool     loop    = false;
    bool     stop_with_entity = true; // the entity's death stops it; false: it stays where the entity last was
    bool     pause_with_sim   = true;
    AudioBus bus      = AudioBus::Sfx;
    u8       priority = 1;
};

// The listener, to set from startup or a handler; a system declares `writes = "audio3.listener"`.
// Returns: null if audio3 is not up.
Listener3* audio3_listener(Engine& e);

// Starts a sound. Looping sounds of one asset asked for in one tick start a tick apart
// (audio makes one start of a sound asked for twice in a tick); of sounds that do not
// loop, the loudest at the listener plays and the others are dropped.
// Returns: its handle; null if the system did not declare the append.
Handle audio3_play(TickContext& ctx, const Sound3Play& play);
// Stops it now. A handle whose sound has finished is ignored.
void audio3_stop(TickContext& ctx, Handle sound);
// Moves it: its place, or its offset from its entity.
void audio3_move(TickContext& ctx, Handle sound, point3 at);
// Its volume at `min` and its pitch.
void audio3_set(TickContext& ctx, Handle sound, f32 volume, f32 pitch);

// The same from outside the schedule (startup, a handler on the main thread between ticks).
Handle audio3_play(Engine& e, const Sound3Play& play);
void   audio3_stop(Engine& e, Handle sound);

// The arithmetic, on its own. The gain in [0, 1] at `distance`:
//   1 within min;  g(d) = min / (min + rolloff * (d - min));  (g(d) - g(max)) / (1 - g(max)) between;  0 from max.
f32 audio3_gain(f32 distance, f32 min, f32 max, f32 rolloff);
// The pan in [-1, 1] of a sound at `at`: the unit direction to it along the listener's
// right, times distance / min inside `min`.
f32 audio3_pan(const Listener3& listener, point3 at, f32 min);

struct Audio3Stats {
    u32 sounds  = 0; // in the table: playing, or waiting to start
    u32 waiting = 0; // of those, loops waiting their tick
    u32 started = 0; // voices asked of audio, ever
    u32 merged  = 0; // one-shots dropped for a louder one of the same sound in the tick
    u32 dropped = 0; // the table full, audio out of voices, or the entity already gone
};
Audio3Stats audio3_stats(Engine& e);
// What a sound's voice was last given.
// Returns: false if it is not in the table.
bool audio3_heard(Engine& e, Handle sound, f32* volume, f32* pan);

} // namespace kv
