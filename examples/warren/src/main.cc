#include "korvid/frameloop/frameloop.h"

namespace {
const char* const k_flags[]    = {"--demo"};
const char* const k_recorded[] = {"move"};
constinit const kv::FrameLoopConfig k_config = {
    .title            = "korvid warren",
    .width            = 1280,
    .height           = 720,
    .flags            = kv::Span<const char* const>(k_flags, 1),
    .recorded_actions = kv::Span<const char* const>(k_recorded, 1),
};
}

int main(int argc, char** argv) {
    return kv::frameloop_main(argc, argv, k_config);
}
