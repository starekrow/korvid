// Korvid frameloop: kv_frameloop.h. SKETCH (docs/design/c-abi.md).
#include "korvid_abi/frameloop/kv_frameloop.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/math/abi.h"
#include <string.h>

KV_ABI_TYPE_RECORD(kv_frameloop_config);
KV_ABI_TYPE_RECORD(kv_exit_requested);

namespace kv {

namespace {

static_assert(sizeof(kv_exit_requested) == sizeof(ExitRequested) && (u32)ExitReason::Timer == KV_EXIT_TIMER && (u32)ExitReason::Escape == KV_EXIT_ESCAPE);

// The records kv_frameloop_main was given, freed once the engine is down.
constinit const kv_module* g_cf_modules[32] = {};
constinit u32              g_cf_count = 0;

void cf_release(void*) {
    for (u32 i = 0; i < g_cf_count; ++i) kv_module_free(g_cf_modules[i]);
    g_cf_count = 0;
}

} // namespace

extern "C" {

KV_API void kv_frameloop_config_init(kv_frameloop_config* out) {
    FrameLoopConfig d;
    memset(out, 0, sizeof *out);
    out->struct_size    = sizeof *out;
    out->title          = d.title;
    out->width          = d.width;
    out->height         = d.height;
    out->vsync          = d.vsync;
    out->borderless     = d.borderless;
    out->exit_on_close  = d.exit_on_close;
    out->exit_on_escape = d.exit_on_escape;
    out->run_seconds    = d.run_seconds;
    out->run_ticks      = d.run_ticks;
    out->clear_color    = kv_color{d.clear_color.r, d.clear_color.g, d.clear_color.b, d.clear_color.a};
    out->sprite_rows    = d.sprite_rows;
}

KV_API int32_t kv_frameloop_main(int32_t argc, char** argv, const kv_frameloop_config* config, const kv_module* const* modules, uint32_t count) {
    kv_frameloop_config c;
    kv_frameloop_config_init(&c);
    if (config) memcpy(&c, config, config->struct_size && config->struct_size < sizeof c ? config->struct_size : sizeof c);
    FrameLoopConfig fc;
    fc.title          = c.title ? c.title : fc.title;
    fc.width          = c.width;
    fc.height         = c.height;
    fc.vsync          = c.vsync;
    fc.borderless     = c.borderless;
    fc.exit_on_close  = c.exit_on_close;
    fc.exit_on_escape = c.exit_on_escape;
    fc.run_seconds    = c.run_seconds;
    fc.run_ticks      = c.run_ticks;
    fc.clear_color    = color{c.clear_color.r, c.clear_color.g, c.clear_color.b, c.clear_color.a};
    fc.sprite_rows    = c.sprite_rows;
    if (count > KV_COUNTOF(g_cf_modules)) { KV_ERROR("abi", "kv_frameloop_main: %u modules, and there is room for %u", count, KV_COUNTOF(g_cf_modules)); return 1; }
    for (u32 i = 0; i < count; ++i) g_cf_modules[i] = modules[i];
    g_cf_count = count;
    frameloop_add_modules(Span<const ModuleDesc* const>((const ModuleDesc* const*)modules, count), cf_release, nullptr);
    return frameloop_main(argc, argv, fc);
}

} // extern "C"

namespace {

constexpr kv_abi_field k_cf_config[] = {KV_ABI_FIELDS(kv_frameloop_config, struct_size, title, width, height, vsync, borderless, exit_on_close,
                                                            exit_on_escape, run_seconds, run_ticks, clear_color, sprite_rows)};
constexpr kv_abi_field k_cf_exit[]   = {KV_ABI_FIELDS(kv_exit_requested, (reason, .of = "KV_EXIT"))};
constinit const kv_abi_record k_cf_records[] = {KV_ABI_RECORD(kv_frameloop_config, k_cf_config), KV_ABI_RECORD_OF(kv_exit_requested, k_cf_exit, ExitRequested)};
KV_ABI_PARAMS(kv_frameloop_config_init, (out, .dir = KV_ABI_DIR_OUT, .flags = KV_ABI_FLAG_INIT));
KV_ABI_PARAMS(kv_frameloop_main, argc, (argv, .len = "argc"), (config, .flags = KV_ABI_FLAG_NULLABLE), (modules, .flags = KV_ABI_FLAG_NULLABLE, .len = "count"), count);
KV_ABI_PARAMS(kv_abi_frameloop);
constinit const kv_abi_fn k_cf_fns[] = {KV_ABI_FN(kv_frameloop_config_init), KV_ABI_FN(kv_frameloop_main), KV_ABI_FN(kv_abi_frameloop)};
constinit const kv_abi_const k_cf_consts[] = {KV_ABI_ENUM(KV_EXIT, KV_EXIT_WINDOW_CLOSED, KV_EXIT_ESCAPE, KV_EXIT_TIMER)};
constinit const kv_abi_table k_cf_table = {
    "frameloop", KV_ABI_VERSION,
    k_cf_fns, KV_COUNTOF(k_cf_fns), k_cf_records, KV_COUNTOF(k_cf_records), k_cf_consts, KV_COUNTOF(k_cf_consts),
};

} // namespace

extern "C" KV_API const kv_abi_table* kv_abi_frameloop(void) { return &k_cf_table; }

} // namespace kv
