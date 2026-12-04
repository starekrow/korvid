// Korvid platform: input values. Input that is not an action: a few floats a module makes
// from the devices each sim tick for the sim to read, such as the pointer as a ray in the
// world (camera3). They live here, beside the actions, so that they are input as the
// actions are: sampled once a tick in the Input phase, driven by an override where a
// replay or a test stands in for the devices, and recorded by the frame loop
// (FrameLoopConfig::recorded_values) so that a replay hands the sim what the recording's
// player gave it.
//
//   u32 id = input_value(e, "camera3.pointer", 7);       // at startup: a name, how many floats
//
//   void pointer(TickContext& ctx) {                      // Input, after input.sample;
//       InputValues& vs = *ctx.resource<InputValues>("input.values"); // writes "input.values"
//       f32 v[7] = { ...what the devices say this tick... };
//       input_value_sample(vs, id, v);                    // v is now the value in effect:
//       ...keep v where the sim reads it...               // the devices', or an override's
//   }
//
// The module that samples a value owns where the sim reads it (its own resource); this
// table is what makes it input.
#pragma once
#include "korvid/core/types.h"

namespace kv {

struct Engine;

constexpr u32 KV_INPUT_VALUES       = 8;
constexpr u32 KV_INPUT_VALUE_FLOATS = 8;
constexpr u32 KV_INPUT_VALUE_NONE   = 0xFFFFFFFFu;

struct InputValue {
    char name[32];
    f32  v[KV_INPUT_VALUE_FLOATS];          // as of its last sample
    u32  count;                             // how many floats it is
    bool override_set;                      // input_value_override's value replaces the devices' at the next sample
    f32  override_v[KV_INPUT_VALUE_FLOATS];
};

// The resource "input.values".
struct InputValues {
    InputValue values[KV_INPUT_VALUES];
    u32        count = 0;

    u32 find(const char* name) const;
};

// Declares a value of `floats` floats (at most KV_INPUT_VALUE_FLOATS), zero until sampled;
// the same name again is the same value. Call it at startup.
// Returns: its id, or KV_INPUT_VALUE_NONE, logged, when the table is full, the name too
// long, or the count out of range or not what the name was declared with.
u32 input_value(Engine& e, const char* name, u32 floats);

// One tick's sample, from the one system that owns the value, in the Input phase after
// input.sample: `v` comes in as what the devices say and goes out as the value in effect,
// which is an override's if one is waiting (it is used up) and `v` itself otherwise. The
// table keeps it. An id of KV_INPUT_VALUE_NONE leaves `v` as it is.
void input_value_sample(InputValues& values, u32 id, f32* v);

// Stands in for the devices at the value's next sample: a replay's, a test's. `count`
// floats, the value's own count or fewer (the rest are zero).
void input_value_override(Engine& e, const char* name, const f32* v, u32 count);

// The values as of their last samples: for code outside the schedule. Systems read the
// resource "input.values".
const InputValues* input_values_get(Engine& e);

} // namespace kv
