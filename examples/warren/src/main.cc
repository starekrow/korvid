#include "korvid/frameloop/frameloop.h"

namespace {
const char* const k_flags[]    = {"--demo", "--unskinned", "--two", "--no-fx"};
const char* const k_options[]  = {"--bench", "--particle-sort"};
// What a recording keeps: the walk, the click and the swing, and where the click pointed, as
// a ray in the world (camera3's pointer), so a replay casts what the player pointed at; and
// since 3D slice 5 the firebolt's throws, the second hero's walk and swing, and which view the pointer was over
// (--two). Records name their action or value by its place here, so new ones go at the end
// and earlier recordings replay as they were.
const char* const k_recorded[] = {"move", "click", "swing", "move2", "swing2", "throw", "throw2"};
const char* const k_values[]   = {"camera3.pointer", "camera3.pointer_view"};
constinit const kv::FrameLoopConfig k_config = {
    .title            = "korvid warren",
    .width            = 1280,
    .height           = 720,
    .flags            = kv::Span<const char* const>(k_flags, KV_COUNTOF(k_flags)),
    .options          = kv::Span<const char* const>(k_options, KV_COUNTOF(k_options)),
    .recorded_actions = kv::Span<const char* const>(k_recorded, KV_COUNTOF(k_recorded)),
    .recorded_values  = kv::Span<const char* const>(k_values, KV_COUNTOF(k_values)),
};
}

int main(int argc, char** argv) {
    return kv::frameloop_main(argc, argv, k_config);
}
