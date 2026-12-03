// viewer3: the model viewer. `viewer3 FILE` (a .blend, .gltf, .glb or .mok), or
// `viewer3 --asset PATH` for a model in its own tree; frameloop's options after.
#include "korvid/frameloop/frameloop.h"
#include <string.h>

namespace kv { extern const char* g_viewer3_source; }

namespace {
const char* const k_flags[]   = {"--no-watch"};
const char* const k_options[] = {"--shot", "--asset"};
constinit const kv::FrameLoopConfig k_config = {
    .title          = "korvid viewer3",
    .width          = 1440,
    .height         = 900,
    .exit_on_escape = false, // Escape closes the panel's menus
    .flags          = kv::Span<const char* const>(k_flags, 1),
    .options        = kv::Span<const char* const>(k_options, 2),
};
}

int main(int argc, char** argv) {
    // The source, first, before frameloop's options.
    if (argc > 1 && argv[1][0] != '-') {
        kv::g_viewer3_source = argv[1];
        argv[1] = argv[0];
        return kv::frameloop_main(argc - 1, argv + 1, k_config);
    }
    return kv::frameloop_main(argc, argv, k_config);
}
