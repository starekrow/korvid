#include "korvid/frameloop/frameloop.h"

namespace {
const char* const k_flags[]   = {"--demo", "--blended"};
const char* const k_options[] = {"--bench", "--lights", "--samples", "--views", "--particles", "--particle-sort", "--soft", "--decals"};
constinit const kv::FrameLoopConfig k_config = {
    .title   = "korvid orbit",
    .width   = 1280,
    .height  = 720,
    .flags   = kv::Span<const char* const>(k_flags, 2),
    .options = kv::Span<const char* const>(k_options, 8),
};
}

int main(int argc, char** argv) {
    return kv::frameloop_main(argc, argv, k_config);
}
