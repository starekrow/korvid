// viewer3: the model viewer. `viewer3 FILE` (a .blend, .gltf, .glb or .mok; an .efkefc or .eok), or
// `viewer3 --asset PATH` for a model in its own tree; frameloop's options after.
// `viewer3 KIT.glb --tileset` writes a kit's Tiled tileset beside it and exits.
#include "korvid/frameloop/frameloop.h"
#include <string.h>

namespace kv { extern const char* g_viewer3_source; }

namespace {
const char* const k_flags[]   = {"--no-watch", "--tileset"};
const char* const k_options[] = {"--shot", "--asset", "--cell", "--clip", "--clip-time"};
constinit const kv::FrameLoopConfig k_config = {
    .title          = "korvid viewer3",
    .width          = 1440,
    .height         = 900,
    .exit_on_escape = false, // Escape closes the panel's menus
    .flags          = kv::Span<const char* const>(k_flags, 2),
    .options        = kv::Span<const char* const>(k_options, KV_COUNTOF(k_options)),
};
}

int main(int argc, char** argv) {
    // --tileset draws a kit's pieces into a picture others must get byte for byte: the CPU
    // renderer at a pixel a pixel, in a window 16 tiles of 64 pixels each way (shown while
    // it works: a hidden window draws no frames).
    kv::FrameLoopConfig config = k_config;
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--tileset")) {
            config.renderer = kv::RendererBackend::Cpu;
            config.cpu_scale = 1;
            config.width = config.height = 1024;
            config.report_every_seconds = 0;
        }
    // The source, first, before frameloop's options.
    if (argc > 1 && argv[1][0] != '-') {
        kv::g_viewer3_source = argv[1];
        argv[1] = argv[0];
        return kv::frameloop_main(argc - 1, argv + 1, config);
    }
    return kv::frameloop_main(argc, argv, config);
}
