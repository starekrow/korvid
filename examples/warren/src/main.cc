#include "korvid/frameloop/frameloop.h"

namespace {
const char* const k_flags[]    = {"--demo", "--unskinned"};
const char* const k_options[]  = {"--bench"};
// What a recording keeps: the walk, the click and the swing, and where the click pointed, as
// a ray in the world (camera3's pointer), so a replay casts what the player pointed at.
const char* const k_recorded[] = {"move", "click", "swing"};
const char* const k_values[]   = {"camera3.pointer"};
constinit const kv::FrameLoopConfig k_config = {
    .title            = "korvid warren",
    .width            = 1280,
    .height           = 720,
    .flags            = kv::Span<const char* const>(k_flags, KV_COUNTOF(k_flags)),
    .options          = kv::Span<const char* const>(k_options, 1),
    .recorded_actions = kv::Span<const char* const>(k_recorded, KV_COUNTOF(k_recorded)),
    .recorded_values  = kv::Span<const char* const>(k_values, 1),
};
}

int main(int argc, char** argv) {
    return kv::frameloop_main(argc, argv, k_config);
}
