// Input values (korvid/platform_hid/values.h).
#include "korvid/platform_hid/values.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/platform_hid/module.h"
#include <string.h>

namespace kv {

namespace {

HidState* values_state(Engine& e) { return engine_module_state_as<HidState>(e, "platform_hid"); }

} // namespace

u32 InputValues::find(const char* name) const {
    for (u32 i = 0; i < count; ++i)
        if (!strcmp(values[i].name, name)) return i;
    return KV_INPUT_VALUE_NONE;
}

u32 input_value(Engine& e, const char* name, u32 floats) {
    HidState* s = values_state(e);
    if (!s) return KV_INPUT_VALUE_NONE;
    InputValues& vs = s->values;
    u32 id = vs.find(name);
    if (id != KV_INPUT_VALUE_NONE) {
        if (vs.values[id].count == floats) return id;
        KV_ERROR("input", "value '%s' is %u floats, and is declared again as %u", name, vs.values[id].count, floats);
        return KV_INPUT_VALUE_NONE;
    }
    if (floats == 0 || floats > KV_INPUT_VALUE_FLOATS || strlen(name) >= sizeof vs.values[0].name || vs.count == KV_INPUT_VALUES) {
        KV_ERROR("input", "value '%s' of %u floats: at most %u values, of 1 to %u floats, names under %u characters", name, floats, KV_INPUT_VALUES,
                 KV_INPUT_VALUE_FLOATS, (u32)sizeof vs.values[0].name);
        return KV_INPUT_VALUE_NONE;
    }
    InputValue& v = vs.values[vs.count];
    v = InputValue{};
    memcpy(v.name, name, strlen(name) + 1);
    v.count = floats;
    return vs.count++;
}

void input_value_sample(InputValues& values, u32 id, f32* v) {
    if (id >= values.count) return;
    InputValue& iv = values.values[id];
    if (iv.override_set) {
        for (u32 i = 0; i < iv.count; ++i) v[i] = iv.override_v[i];
        iv.override_set = false;
    }
    for (u32 i = 0; i < iv.count; ++i) iv.v[i] = v[i];
}

void input_value_override(Engine& e, const char* name, const f32* v, u32 count) {
    HidState* s = values_state(e);
    u32 id = s ? s->values.find(name) : KV_INPUT_VALUE_NONE;
    if (id == KV_INPUT_VALUE_NONE) return;
    InputValue& iv = s->values.values[id];
    for (u32 i = 0; i < iv.count; ++i) iv.override_v[i] = i < count ? v[i] : 0.0f;
    iv.override_set = true;
}

const InputValues* input_values_get(Engine& e) {
    HidState* s = values_state(e);
    return s ? &s->values : nullptr;
}

} // namespace kv
