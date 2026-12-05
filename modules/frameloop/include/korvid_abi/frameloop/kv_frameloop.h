/* Korvid frameloop: the window and the loop, from C. SKETCH (docs/design/c-abi.md).
 *
 * What a game's main calls: the window, the renderer, the loop and the command line are
 * the frameloop module's (korvid/frameloop/frameloop.h). A C program brings its own
 * modules as records it built (kv_module_build), which start after the ones the
 * executable links.
 *
 *   int main(int argc, char** argv) {
 *       kv_frameloop_config config;
 *       kv_frameloop_config_init(&config);
 *       config.title = "hello";
 *       const kv_module* game = kv_module_build(&k_game);
 *       return kv_frameloop_main(argc, argv, &config, &game, 1);
 *   }
 */
#pragma once
#include "korvid_abi/core/kv_api.h"
#include "korvid_abi/math/kv_math.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the loop opens and how it runs: the fields of kv::FrameLoopConfig a first game
 * sets. kv_frameloop_config_init gives the defaults; zeros are not them. */
typedef struct kv_frameloop_config {
    uint32_t    struct_size;
    const char* title;
    uint32_t    width, height;  /* the window, in pixels */
    bool        vsync;
    bool        borderless;
    bool        exit_on_close;  /* the window's close button emits ExitRequested */
    bool        exit_on_escape; /* so does Escape */
    double      run_seconds;    /* >= 0: ExitRequested after this long */
    uint64_t    run_ticks;      /* > 0: ExitRequested at this sim tick */
    kv_color    clear_color;
    uint32_t    sprite_rows;    /* how many sprites the game expects; 0: the default */
} kv_frameloop_config;

/* The defaults, and struct_size. */
KV_API void kv_frameloop_config_init(kv_frameloop_config* out);

/* Parses argv over `config`, starts the engine over the linked modules and then `modules`
 * in the order given, runs the loop, and returns the process exit code: 0, 2 for a bad
 * option, 1 for an engine that would not start. Call it once, from main. It takes the
 * modules: each is freed (kv_module_free) once the engine is down, so the caller does
 * not. `config` may be null; at most 32 modules. */
KV_API int32_t kv_frameloop_main(int32_t argc, char** argv, const kv_frameloop_config* config, const kv_module* const* modules, uint32_t count);

/* The event type "ExitRequested": why someone wants out. The game answers with
 * kv_engine_request_quit when it is ready. */
enum { KV_EXIT_WINDOW_CLOSED, KV_EXIT_ESCAPE, KV_EXIT_TIMER }; /* kv::ExitReason */
typedef struct kv_exit_requested { uint8_t reason; } kv_exit_requested;

/* frameloop's table of the above (korvid_abi/core/kv_api.h). */
KV_API const kv_abi_table* kv_abi_frameloop(void);

#ifdef __cplusplus
}
#endif
