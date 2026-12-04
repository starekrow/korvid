// Input values: declared by name and size, the same name the same value; a sample keeps
// what the devices said; an override stands in for one sample and is used up; the table's
// limits are refused by name.
#include "korvid/platform_hid/values.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

void test_values(kv::TestCtx& c) {
    using namespace kv;
    c.begin("input values");
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    u32 ray = input_value(e, "t.ray", 7), dial = input_value(e, "t.dial", 1);
    KV_CHECK(c, ray == 0 && dial == 1 && input_value(e, "t.ray", 7) == ray);
    KV_CHECK(c, input_value(e, "t.ray", 3) == KV_INPUT_VALUE_NONE);                         // not what it was declared with
    KV_CHECK(c, input_value(e, "t.wide", 9) == KV_INPUT_VALUE_NONE && input_value(e, "t.none", 0) == KV_INPUT_VALUE_NONE);
    KV_CHECK(c, input_value(e, "a name far too long for the table to hold it", 1) == KV_INPUT_VALUE_NONE);
    const InputValues& vs = *input_values_get(e);
    KV_CHECK(c, vs.count == 2 && vs.find("t.dial") == dial && vs.find("t.nope") == KV_INPUT_VALUE_NONE && vs.values[ray].count == 7);
    InputValues& w = engine_module_state_as<HidState>(e, "platform_hid")->values;

    // A sample keeps what the devices said, and hands it back.
    f32 v[7] = {1, 2, 3, 4, 5, 6, 7};
    input_value_sample(w, ray, v);
    KV_CHECK(c, v[0] == 1 && v[6] == 7 && vs.values[ray].v[3] == 4);
    // An override stands in for the next sample, once; a short one is zero past its end.
    const f32 from_file[3] = {10, 20, 30};
    input_value_override(e, "t.ray", from_file, 3);
    input_value_override(e, "t.nope", from_file, 3); // not a value: ignored
    f32 live[7] = {1, 1, 1, 1, 1, 1, 1};
    input_value_sample(w, ray, live);
    KV_CHECK(c, live[0] == 10 && live[2] == 30 && live[3] == 0 && vs.values[ray].v[1] == 20);
    f32 next[7] = {9, 9, 9, 9, 9, 9, 9};
    input_value_sample(w, ray, next);
    KV_CHECK(c, next[0] == 9 && vs.values[ray].v[6] == 9);
    // No such value: the caller's floats are left alone.
    f32 lone[1] = {5};
    input_value_sample(w, KV_INPUT_VALUE_NONE, lone);
    KV_CHECK(c, lone[0] == 5);
    engine_shutdown(e);
}
