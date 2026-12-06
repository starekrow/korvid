#include "korvid/frameloop/frameloop.h"
#include "korvid/core/format.h"
#include "korvid/core/os_thread.h"
#include "korvid/frameloop/module.h"
#include "frameloop_internal.h"
#include "korvid/asset/font.h"
#include "korvid/cli/module.h"
#include "korvid/core/arena.h"
#include "korvid/core/engine.h"
#include "korvid/core/os_process.h"
#include "korvid/core/log.h"
#include "korvid/core/name.h"
#include "korvid/core/profile.h"
#include "korvid/core/time.h"
#include "korvid/dejavu/dejavu.h"
#include "korvid/platform_hid/events.h"
#include "korvid/platform/module.h"
#include "korvid/platform/io.h"
#include "korvid/platform/power.h"
#include "korvid/platform_hid/module.h"
#include "korvid/touchpad/module.h"
#include "korvid/render/renderer.h"
#include "korvid/sprite/camera.h"
#include "korvid/sprite/module.h"
#include "korvid/sprite/transform2.h"
#include "korvid/sprite_text/sprite_text.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace kv {

namespace {

// Set by frameloop_main before engine_init; read by startup. Plain static storage.
FrameLoopConfig g_config;
// What a host added to the linked modules (frameloop_add_modules), and how it takes them back.
constinit const ModuleDesc* g_added[32] = {};
constinit u32               g_added_count = 0;
constinit void            (*g_added_release)(void*) = nullptr;
constinit void*             g_added_user = nullptr;

void release_added() {
    if (g_added_release) g_added_release(g_added_user);
    g_added_release = nullptr;
    g_added_count   = 0;
}
f64             g_hitch_ms     = 0.0;
RenderStall     g_stall        = RenderStall::None; // --dev-stall WHERE:SECONDS (dev builds)
f64             g_stall_s      = 0.0;
bool            g_hash_ticks   = false;
bool            g_hash_systems = false;
bool            g_trace_events = false;
u64             g_flags_given  = 0; // bit i: config.flags[i] was on the command line
struct GivenOption { u32 option; const char* value; }; // config.options[option], and what followed it
GivenOption     g_options[32];
u32             g_option_count = 0;
// --capacity ktable=N, repeatable: over the game's config, which keeps its own as well.
char            g_capacity_names[16][64];
KTableCapacity  g_capacities[32];
u32             g_capacity_count = 0;
u32             g_threads      = 0; // 0: every core
f64             g_rate         = 0.0; // --rate X: the developer's rate from the start (0: the engine's, 1)
EarlyReadsChoice g_early_reads = EarlyReadsChoice::PerKTable;
const char*     g_trace_path   = nullptr; // --profile FILE
bool            g_prof_report  = false;   // --prof-report: the top zones with the fps line
const char*     g_shot_path    = nullptr; // --screenshot FILE: one frame as a PPM
u64             g_shot_frame   = 90;      // --screenshot-frame N: which one
u64             g_shot_tick    = 0;       // --screenshot-tick N: the first frame at or past tick N, counting every tick but those a load held
bool            g_shot_taken   = false;
PathBuf         g_cli_shot;               // the CLI's `screenshot FILE`: the next frame drawn
u64             g_shot_ticks   = 0;       // ticks run outside a level load's hold
bool            g_check_sort   = false;   // --check-sort: verify the GPU sort every 30th frame
CliConfig       g_cli;                    // --cli-port N, --cli-stdin, --cli-ascii
PlatformMounts  g_mounts;                 // --pack FILE (repeatable), --assets DIR
f64             g_idle_margin  = 0.0015;  // --idle-margin-ms N: slack kept back from idle work
bool            g_idle         = true;    // --no-idle: no slack for the Work cycle, one cycle a frame
bool            g_overlay      = false;   // --overlay: the report on screen
bool            g_touchpad     = false;   // --touchpad: the on-screen pad, the mouse a finger

constexpr u32 kOverlayLines = 8;
constexpr f32 kOverlayPx    = 16.0f;
constinit u32 g_overlay_ktable = 0;

struct FrameLoopState {
    FrameLoopConfig config;
    HostWindow*     window   = nullptr; // platform's
    Renderer*       renderer = nullptr; // the bound backend's
    Engine*         engine   = nullptr; // for the frames run inside an OS modal loop
    f64             prev     = 0.0;     // when the last frame began, the loop's or a modal one's
    u64             modal_frames = 0;   // frames run inside an OS modal loop (a live resize)
    u32             presented_w = 0, presented_h = 0;
    u64             deltas_in_window = 0; // deltas the frames since the last report applied
    // Pacing::OnDemand: frames still owed after the last activity, when the last frame was,
    // and the polls that found nothing to do.
    u32             demand_tail = 0;
    // The Work cycle's deadline: the time between frames drawn and what a render costs the
    // CPU besides its wait, both smoothed.
    f64             period = 1.0 / 60.0, render_cpu = 0.0, last_frame_start = 0.0;
    f64             demand_last = 0.0;
    bool            self_paced = false; // the renderer does not wait for the display: run() does
    f64             run_start  = 0.0;   // when run() began: --run-seconds' end bounds a wait
    bool            waker_said = false; // the line about wakers that make a wait a poll, once
    bool            woke = false;       // the last wait ended by a wake (a watched socket): the next pass ticks
    // Over the run: frames drawn, and (Pacing::Decoupled) ticks run in passes that drew nothing.
    u64             frames_drawn = 0;
    u64             ticks_alone  = 0;
    bool            was_hidden   = false; // the window was not seen at the last pass that looked
    u64             hidden_passes = 0;
    // The GPU's frames over the report window (renderer_gpu_stats, a frame late), when measured.
    u32             gpu_frames = 0;
    f64             gpu_sum = 0.0, gpu_worst = 0.0, gpu_sort = 0.0, gpu_draw = 0.0;
    f64             gpu_overdraw = 0.0;
    f64             wait_ema   = 0.0;    // the renderer's blocked time per frame, smoothed
    f64             work_total = 0.0;    // seconds of the Work cycle in the report window
    u64             work_frames = 0;     // frames that ran Work in the window
    bool            timer_fired = false; // the loop raises it; the system emits it once
    bool            timer_sent  = false;
    Handle          overlay_font;              // asset.font, when --overlay
    Handle          overlay_lines[kOverlayLines]; // frameloop.overlay labels, top to bottom
    // Other windows the loop draws (frameloop_open_window; slice 13, KR40), by id, [0] unused:
    // the size and whether seen as last given to their surfaces. The main window's lists'
    // version as last presented: with other windows open, the main one is presented only
    // when something of its own changed.
    HostWindow*     others[KV_WINDOWS] = {};
    u32             other_w[KV_WINDOWS] = {}, other_h[KV_WINDOWS] = {};
    f64             other_sized_at[KV_WINDOWS] = {}; // when each was last given a new size (kResizeEvery)
    u32             other_tw[KV_WINDOWS] = {}, other_th[KV_WINDOWS] = {}; // each one's size as the last tick saw it
    bool            other_seen[KV_WINDOWS] = {};
    u64             main_ui_version = ~0ull;
    u32             main_sprites = 0;  // the sprites the main window last presented
    u64             main_skipped = 0; // frames that left the main window as it was
    // Renders that took longer than kHeldRender (KR45): how many, and the worst of each of
    // renderer_last_times' calls over the run, to say what held them.
    u64             held_renders = 0;
    RenderTimes     held_worst{};
    u64             not_taken    = 0; // renders that missed their deadline (RenderTimes::not_taken)
    u64             surfaces_passed = 0; // other windows passed over for want of an image (KR67)
    f64             surface_retry_at = 0.0; // till then, lists a window passed over has yet to draw want no frame
    f64             no_frame_before = 0.0; // a present that blocked holds off the next frame till then
    AwakeHold       display_hold;        // the display held on while the game is being played (KR47)
    u64             held_off     = 0;   // presents that blocked and held off the next frame
};

// A render this long held the loop's ticks (engine slice 14, KR45): said in the log, with
// where its time went, the first few times and then counted.
constexpr f64 kHeldRender = 0.050;
constexpr u64 kHeldLogged = 5;
// A render is begun with a deadline this many ticks away (RenderView::deadline): a display
// that is not taking frames costs the ticks at most that (KR45). A frame not taken is tried
// again after kRetryNotTaken, the passes between ticking alone under decoupled pacing.
constexpr f64 kDeadlineTicks = 2.0;
constexpr f64 kRetryNotTaken = 0.050;
// Another window passed over for want of an image (KR67) is tried again this soon: a quarter
// of a 60 Hz refresh, so it is drawn about when the compositor gives the image back, without
// spinning while it holds them.
constexpr f64 kRetrySurface = 0.004;
// Another window is given a new size this often at most (engine slice 17, KR67): a fast
// mouse has GNOME configure a window being resized every few ms, and each size is a new
// swapchain. One that comes sooner waits for a frame at this time, so the last always lands.
constexpr f64 kResizeEvery = 0.010;
// A present cannot be given a deadline: one that held the loop past kHeldRender holds off the
// next frame this many times as long, the passes between ticking alone, so the ticks have at
// least that share of the time. With presents that block for good it is a share, not all.
constexpr f64 kPresentBackoff = 3.0;

// Whether any window the loop draws is seen: the main one, or another.
bool any_shown(const FrameLoopState& s) {
    if (!s.window || s.window->visible()) return true;
    for (u32 i = 1; i < KV_WINDOWS; ++i) if (s.others[i] && s.others[i]->is_open() && s.others[i]->visible()) return true;
    return false;
}

// Whether another window has something to draw: a size its surface was not given (once it
// may be given one, kResizeEvery; till then a frame is asked for at that time), or lists
// changed since it presented. Lists a window was passed over with (no image ready, KR67)
// want no frame till its retry: else every pass drew again at once and found no image, a
// spin as long as the compositor held them (every frame under FIFO, with a window drawn
// each tick).
bool others_want(Engine& engine, const FrameLoopState& s) {
    bool any = false;
    f64 now = time_now();
    for (u32 i = 1; i < KV_WINDOWS; ++i) {
        const HostWindow* o = s.others[i];
        if (!o || !o->is_open()) continue;
        any = true;
        if (o->visible() != s.other_seen[i]) return true;
        if (s.other_tw[i] != s.other_w[i] || s.other_th[i] != s.other_h[i]) {
            f64 due = s.other_sized_at[i] + kResizeEvery;
            if (now >= due) return true;
            engine_want_frame_at(engine, due);
        }
    }
    return any && s.renderer && now >= s.surface_retry_at && renderer_surface_pending(s.renderer);
}

// The ticks owed, and the other windows' sizes as they saw them: another window's surface
// takes the size its lists were laid out for, not one that came since (engine slice 17,
// KR67). A frame drawn between ticks at a newer size drew the last tick's lists into it,
// and a window made smaller (Blackwing's playlist, laid out from its WindowResized events)
// lost what was below the new edge until the next tick.
u32 run_ticks(Engine& engine, FrameLoopState* s, f64 dt) {
    u32 ran = engine_frame(engine, dt);
    if (ran && s)
        for (u32 i = 1; i < KV_WINDOWS; ++i)
            if (const HostWindow* o = s->others[i]; o && o->is_open()) { s->other_tw[i] = o->width(); s->other_th[i] = o->height(); }
    return ran;
}

// Wall clock in the exact format libwayland's WAYLAND_DEBUG uses (realtime microseconds
// truncated to 32 bits, printed as ms), so hitch lines line up with a protocol trace.
f64 wayland_debug_stamp() {
    struct timespec tp;
    timespec_get(&tp, TIME_UTC); // C11: the realtime clock, on every platform
    u32 us = (u32)((u64)tp.tv_sec * 1000000u + (u64)tp.tv_nsec / 1000u);
    return (f64)us / 1000.0;
}

// Index + 1 of a game flag, or 0.
u32 game_flag(const FrameLoopConfig& cfg, const char* arg) {
    for (u32 i = 0; i < cfg.flags.len && i < 64; ++i)
        if (strcmp(cfg.flags[i], arg) == 0) return i + 1;
    return 0;
}

// Index + 1 of a game option (a flag with a value), or 0.
u32 game_option(const FrameLoopConfig& cfg, const char* arg) {
    for (u32 i = 0; i < cfg.options.len; ++i)
        if (strcmp(cfg.options[i], arg) == 0) return i + 1;
    return 0;
}

// A replay's game argument, as the command line's would be: a flag (false), or an option
// and its value (true: it took the value).
bool apply_game_arg(const char* arg, const char* value) {
    if (strcmp(arg, "--seed") == 0 && value) { g_config.engine.seed = strtoull(value, nullptr, 0); return true; }
    if (u32 f = game_flag(g_config, arg)) { g_flags_given |= (u64)1 << (f - 1); return false; }
    if (u32 o = game_option(g_config, arg); o && value) {
        if (g_option_count < KV_COUNTOF(g_options)) g_options[g_option_count++] = GivenOption{o - 1, value};
        return true;
    }
    KV_WARN("frameloop", "replay: the game takes no argument '%s'", arg);
    return false;
}

// --goldberg PORT and --no-goldberg, for asset_live (which reads KV_GOLDBERG, and is not this
// module's to call): a dev build's connection to a running goldberg watch.
void set_goldberg(const char* value) { os_env_set("KV_GOLDBERG", value); }

bool parse_options(int argc, char** argv, FrameLoopConfig& cfg) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--run-seconds") == 0 && i + 1 < argc) cfg.run_seconds = atof(argv[++i]);
        else if (strcmp(argv[i], "--run-ticks") == 0 && i + 1 < argc) cfg.run_ticks = strtoull(argv[++i], nullptr, 10);
        else if (strcmp(argv[i], "--goldberg") == 0 && i + 1 < argc) set_goldberg(argv[++i]);
        else if (strcmp(argv[i], "--no-goldberg") == 0) set_goldberg("off");
        else if (strcmp(argv[i], "--quiet") == 0) log_set_level(LogLevel::Warn);
        else if (strcmp(argv[i], "--no-validation") == 0) cfg.validation = false;
        else if (strcmp(argv[i], "--validation") == 0) cfg.validation = true;
        else if (strcmp(argv[i], "--no-vsync") == 0) cfg.vsync = false;
        else if (strcmp(argv[i], "--renderer") == 0 && i + 1 < argc) {
            if (!renderer_backend_parse(argv[++i], &cfg.renderer)) { KV_ERROR("frameloop", "--renderer takes auto, gpu or cpu, not '%s'", argv[i]); return false; }
        }
        else if (strcmp(argv[i], "--cpu-shaders") == 0 && i + 1 < argc) {
            const char* v = argv[++i];
            if (!strcmp(v, "all")) cfg.cpu_shaders = true;
            else if (!strcmp(v, "none")) cfg.cpu_shaders = false;
            else { KV_ERROR("frameloop", "--cpu-shaders takes all or none, not '%s'", v); return false; }
        }
        else if (strcmp(argv[i], "--cpu-scale") == 0 && i + 1 < argc) {
            const char* v = argv[++i];
            int n = atoi(v);
            if (!strcmp(v, "auto")) cfg.cpu_scale = 0;
            else if (n >= 1 && n <= 8) cfg.cpu_scale = (u32)n;
            else { KV_ERROR("frameloop", "--cpu-scale takes auto or 1 to 8, not '%s'", v); return false; }
        }
        else if (strcmp(argv[i], "--cpu-quality") == 0 && i + 1 < argc) {
            const char* v = argv[++i];
            if (!cpu_quality_parse(v, &cfg.cpu_quality)) { KV_ERROR("frameloop", "--cpu-quality takes fast or good, not '%s'", v); return false; }
        }
        else if (strcmp(argv[i], "--pacing") == 0 && i + 1 < argc) {
            const char* v = argv[++i];
            if (!strcmp(v, "demand")) cfg.pacing = Pacing::OnDemand;
            else if (!strcmp(v, "continuous")) cfg.pacing = Pacing::Continuous;
            else if (!strcmp(v, "decoupled")) cfg.pacing = Pacing::Decoupled;
            else { KV_ERROR("frameloop", "--pacing takes demand, continuous or decoupled, not '%s'", v); return false; }
        }
        else if (strcmp(argv[i], "--borderless") == 0) cfg.borderless = true;
        else if (strcmp(argv[i], "--transparent") == 0) cfg.transparent = true;
        else if (strcmp(argv[i], "--hidden") == 0) cfg.hidden = true;
        else if (strcmp(argv[i], "--hitch-ms") == 0 && i + 1 < argc) g_hitch_ms = atof(argv[++i]);
        else if (strcmp(argv[i], "--dev-stall") == 0 && i + 1 < argc) {
            const char* v = argv[++i];
            const char* colon = strchr(v, ':');
            usize n = colon ? (usize)(colon - v) : strlen(v);
            g_stall_s = colon ? atof(colon + 1) : 1.0;
            if (n == 5 && strncmp(v, "fence", 5) == 0) g_stall = RenderStall::Fence;
            else if (n == 7 && strncmp(v, "acquire", 7) == 0) g_stall = RenderStall::Acquire;
            else if (n == 7 && strncmp(v, "present", 7) == 0) g_stall = RenderStall::Present;
            else { KV_ERROR("frameloop", "--dev-stall takes fence, acquire or present, and :SECONDS (1 if left out), not '%s'", v); return false; }
            if (!(g_stall_s > 0.0)) { KV_ERROR("frameloop", "--dev-stall %s: the seconds must be positive", v); return false; }
        }
        else if (strcmp(argv[i], "--hash") == 0) g_hash_ticks = true;
        else if (strcmp(argv[i], "--hash-systems") == 0) g_hash_systems = true;
        else if (strcmp(argv[i], "--trace-events") == 0) g_trace_events = true;
        else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) g_threads = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            unsigned w = 0, h = 0;
            if (sscanf(argv[++i], "%ux%u", &w, &h) != 2 || !w || !h) { KV_ERROR("frameloop", "--size takes WxH, not '%s'", argv[i]); return false; }
            cfg.width = w;
            cfg.height = h;
        }
        else if (strcmp(argv[i], "--pos") == 0 && i + 1 < argc) {
            int x = 0, y = 0;
            if (sscanf(argv[++i], "%d,%d", &x, &y) != 2) { KV_ERROR("frameloop", "--pos takes X,Y, not '%s'", argv[i]); return false; }
            cfg.x = x;
            cfg.y = y;
            cfg.placed = true;
        }
        else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            cfg.engine.seed = strtoull(argv[++i], nullptr, 0); // every module's ctx.rng(); a recording keeps it
            replay_keep_arg("--seed");
            replay_keep_arg(argv[i]);
        }
        else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            g_rate = atof(argv[++i]);
            if (!(g_rate > 0.0)) { KV_ERROR("frameloop", "--rate X: X must be positive (the CLI's rate, from the start)"); return false; }
        }
        else if (strcmp(argv[i], "--early-reads") == 0 && i + 1 < argc) {
            const char* v = argv[++i];
            if (!strcmp(v, "order")) g_early_reads = EarlyReadsChoice::Order;
            else if (!strcmp(v, "snapshot")) g_early_reads = EarlyReadsChoice::Snapshot;
            else if (!strcmp(v, "ktable")) g_early_reads = EarlyReadsChoice::PerKTable;
            else { KV_ERROR("frameloop", "--early-reads takes order, snapshot or ktable, not '%s'", v); return false; }
        }
        else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) g_trace_path = argv[++i];
        else if (strcmp(argv[i], "--prof-report") == 0) g_prof_report = true;
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) g_shot_path = argv[++i];
        else if (strcmp(argv[i], "--screenshot-frame") == 0 && i + 1 < argc) g_shot_frame = (u64)atoll(argv[++i]);
        else if (strcmp(argv[i], "--screenshot-tick") == 0 && i + 1 < argc) g_shot_tick = (u64)atoll(argv[++i]);
        else if (strcmp(argv[i], "--check-sort") == 0) g_check_sort = true;
        else if (strcmp(argv[i], "--cli-port") == 0 && i + 1 < argc) g_cli.port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--cli-stdin") == 0) g_cli.stdin_ = true;
        else if (strcmp(argv[i], "--cli-ascii") == 0) g_cli.ascii = true;
        else if (strcmp(argv[i], "--pack") == 0 && i + 1 < argc) {
            if (g_mounts.pack_count >= KV_COUNTOF(g_mounts.packs)) { KV_ERROR("frameloop", "at most %u --pack", (u32)KV_COUNTOF(g_mounts.packs)); return false; }
            g_mounts.packs[g_mounts.pack_count++] = argv[++i];
        }
        else if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) g_mounts.assets_dir = argv[++i];
        else if (strcmp(argv[i], "--io") == 0 && i + 1 < argc) {
            const char* b = argv[++i];
            if (!strcmp(b, "sync")) g_mounts.io_backend = IoBackend::Sync;
            else if (!strcmp(b, "uring") || !strcmp(b, "ring")) g_mounts.io_backend = IoBackend::Ring; // the platform's async ring
            else { KV_ERROR("frameloop", "--io sync, or --io ring (uring): the async ring, io_uring, Windows I/O rings or the Apple family's dispatch ring"); return false; }
        }
        else if (strcmp(argv[i], "--idle-margin-ms") == 0 && i + 1 < argc) g_idle_margin = atof(argv[++i]) * 1e-3;
        else if (strcmp(argv[i], "--no-idle") == 0) g_idle = false;
        else if (strcmp(argv[i], "--overlay") == 0) g_overlay = true;
        else if (strcmp(argv[i], "--touchpad") == 0) g_touchpad = true;
        else if (strcmp(argv[i], "--spike-hunt") == 0) dev_spike_hunt(true);
        else if (strcmp(argv[i], "--sprite-rows") == 0 && i + 1 < argc) cfg.sprite_rows = (u32)strtoul(argv[++i], nullptr, 10);
        else if (strcmp(argv[i], "--capacity") == 0 && i + 1 < argc) {
            const char* arg = argv[++i];
            const char* eq = strchr(arg, '=');
            u32 n = g_capacity_count;
            if (!eq || eq == arg || (usize)(eq - arg) >= sizeof g_capacity_names[0] || n >= KV_COUNTOF(g_capacity_names)) {
                KV_ERROR("frameloop", "--capacity KTABLE=N (a ktable's full name, at most %u of them)", (u32)KV_COUNTOF(g_capacity_names));
                return false;
            }
            memcpy(g_capacity_names[n], arg, (usize)(eq - arg));
            g_capacity_names[n][eq - arg] = 0;
            g_capacities[g_capacity_count++] = KTableCapacity{g_capacity_names[n], (u32)strtoul(eq + 1, nullptr, 10)};
        }
        else if (replay_arg(i, argc, argv)) {}
        else if (u32 f = game_flag(cfg, argv[i])) { g_flags_given |= (u64)1 << (f - 1); replay_keep_arg(argv[i]); }
        else if (u32 o = game_option(cfg, argv[i]); o && i + 1 < argc) {
            if (g_option_count >= KV_COUNTOF(g_options)) { KV_ERROR("frameloop", "at most %u game options", (u32)KV_COUNTOF(g_options)); return false; }
            replay_keep_arg(argv[i]);
            replay_keep_arg(argv[i + 1]);
            g_options[g_option_count++] = GivenOption{o - 1, argv[++i]};
        }
        else {
            KV_ERROR("frameloop", "usage: %s [--run-seconds N] [--quiet] [--validation|--no-validation] "
                                  "[--no-vsync] [--renderer auto|gpu|cpu] [--cpu-shaders all|none] [--cpu-scale auto|N] [--cpu-quality fast|good] [--borderless] [--transparent] [--hidden] [--hitch-ms N] [--hash] [--hash-systems] [--trace-events] [--threads N] [--size WxH] [--rate X] [--early-reads order|snapshot|ktable] "
                                  "[--profile FILE] [--prof-report] [--screenshot FILE] [--screenshot-frame N] [--screenshot-tick N] [--check-sort] [--cli-port N] [--cli-stdin] [--cli-ascii] [--pack FILE]... [--assets DIR] [--io sync|ring] [--idle-margin-ms N] [--no-idle] [--overlay] [--touchpad] [--capacity KTABLE=N]... [--sprite-rows N] [--spike-hunt] [--record FILE] [--replay FILE] [--goldberg PORT] [--no-goldberg]", argv[0]);
            return false;
        }
    }
    return true;
}

// Phase PreSim, with the tick's input sampled: the reasons to leave become one event each.
void frameloop_exit(TickContext& ctx) {
    FrameLoopState& s = ctx.state_as<FrameLoopState>();
    const Input* input = ctx.resource<const Input>("input.state");
    // The main window's close ends the run; another window's is the program's to answer.
    bool closed = false;
    for (const CloseRequested& c : ctx.received<CloseRequested>()) closed = closed || c.window == 0;
    if (s.config.exit_on_close && closed)
        ctx.emit(ExitRequested{ExitReason::WindowClosed});
    if (s.config.exit_on_escape && input && input->sampled.down(Key::Escape))
        ctx.emit(ExitRequested{ExitReason::Escape});
    if (s.config.run_ticks && ctx.tick >= s.config.run_ticks) s.timer_fired = true; // sim ticks, whatever the clock did
    if (s.timer_fired && !s.timer_sent) {
        s.timer_sent = true;
        ctx.emit(ExitRequested{ExitReason::Timer});
    }
}

bool frameloop_startup(Engine& engine, ModuleInstance& self) {
    FrameLoopState* s = arena_push<FrameLoopState>(self.arena);
    if (!s) return false;
    self.set_state(s);
    s->config = g_config;

    WindowDesc desc;
    desc.title      = s->config.title;
    desc.width      = s->config.width;
    desc.height     = s->config.height;
    desc.x          = s->config.x;
    desc.y          = s->config.y;
    desc.placed     = s->config.placed;
    renderer_choose(s->config.renderer); // before the window: it is made for the backend that will draw
    desc.surface    = (WindowSurface)renderer_window_surface();
    desc.vsync      = s->config.vsync;
    desc.borderless = s->config.borderless;
    desc.transparent = s->config.transparent;
    desc.hidden      = s->config.hidden;
    s->window = platform_open_window(engine, desc);
    if (!s->window) return false;

    RendererDesc rd;
    rd.backend       = s->config.renderer;
    rd.cpu_shaders   = s->config.cpu_shaders;
    rd.cpu_scale     = s->config.cpu_scale;
    rd.cpu_quality   = s->config.cpu_quality;
    rd.native_window = s->window->native_handle();
    rd.width         = s->window->width();
    rd.height        = s->window->height();
    rd.vsync         = s->window->vsync();
    rd.transparent   = s->window->transparent();
    rd.validation    = s->config.validation;
    rd.sprite_rows   = s->config.sprite_rows;
    s->renderer = renderer_create(engine, rd);
    if (!s->renderer) return false;
    if (g_stall != RenderStall::None) {
#if KV_DEV
        renderer_dev_stall(s->renderer, g_stall, g_stall_s);
        KV_WARN("frameloop", "--dev-stall: every frame's %s takes %.3f s longer", g_stall == RenderStall::Fence ? "fence" : g_stall == RenderStall::Acquire ? "acquire" : "present", g_stall_s);
#else
        KV_WARN("frameloop", "--dev-stall is for dev builds; ignored");
#endif
    }
    // A present that never waits for the display (a software surface): the loop spaces the
    // frames itself, as vsync would, unless it was asked not to.
    s->self_paced = rd.vsync && !renderer_caps(s->renderer).paced;
    // Where the OS takes the window's surface while the game runs (Android), the renderer
    // lets go of it and takes the next one from inside the pump.
    platform_surface_hook(engine, [](void* user, void* native) {
        if (!renderer_set_surface((Renderer*)user, native)) KV_ERROR("frameloop", "the renderer could not take the window's new surface");
    }, s->renderer);
    if (s->config.sprite_rows) sprite_rows_hint(engine, s->config.sprite_rows); // the extract's tables, sized once too
    if (s->config.touchpad_layout) touchpad_layout(engine, s->config.touchpad_layout);
    if (g_touchpad) touchpad_enable(engine, true); // a touch screen turns it on by itself

    if (g_overlay) {
        s->overlay_font = asset_load_font(engine, KV_DEJAVU_SANS, kOverlayPx);
        KTable* labels = engine_ktable(engine, g_overlay_ktable);
        for (u32 i = 0; i < kOverlayLines; ++i) {
            Text t;
            t.font   = s->overlay_font;
            t.space  = SpriteSpace::Screen;
            t.anchor = ScreenAnchor::TopLeft;
            t.layer  = 127;
            t.tint   = color_rgba(1.0f, 1.0f, 1.0f, 0.9f);
            // Down from the window's top-left corner, whatever its size: the anchor does that.
            s->overlay_lines[i] = labels->spawn(transform2_at(point2{12.0f, -12.0f - kOverlayPx * (1.0f + 1.2f * (f32)i)}), t);
        }
    }
    return true;
}

// The overlay's line i, given `text`. Called at every report.
void overlay_set(Engine& engine, FrameLoopState& s, u32 line, const char* text) {
    if (!g_overlay || line >= kOverlayLines) return;
    KTable* labels = engine_ktable(engine, g_overlay_ktable);
    Text* t = labels->get<Text>(s.overlay_lines[line]);
    if (!t) return;
    sptext_set(*t, "%s", text);
}

constinit const EventTypeDesc k_events[]  = {KV_EVENT(ExitRequested)};
constinit const KTableDesc    k_ktables[] = {
    {.name = ".overlay", .components = "Transform2, Text", .capacity = kOverlayLines, .id = &g_overlay_ktable, .cosmetic = true},
};
constinit const SystemDesc    k_systems[] = {
    {.name = ".exit", .phase = Phase::PreSim, .fn = frameloop_exit, .reads = "input.state, CloseRequested", .emits = "ExitRequested", .runs = RunWhen::Always},
    // Recording and replay (replay.cc), sim ticks only: what the sample made of the named
    // actions; the file's actions before the sample.
    // It reads input.values, so the schedule puts it after every system that samples one.
    {.name = ".record", .phase = Phase::Input, .fn = replay_record, .reads = "input.actions, input.values", .after = "input.sample", .main_thread = true},
    {.name = ".replay", .phase = Phase::Input, .fn = replay_play, .before = "input.sample", .main_thread = true},
};
constinit const HandlerDesc   k_handlers[] = {
    {.name = ".on_sim_reset", KV_ON(SimReset, replay_on_sim_reset), .phase = Phase::Sim},
};

// The frame's slack: what the renderer blocked for last frame (fences, acquire, present)
// is time this frame may give the Work cycle before rendering, less a margin. Smoothed,
// and never more than the last measurement, so one long frame does not buy the next a
// budget it does not have. No vsync, no blocking, no slack.
f64 work_slack(FrameLoopState& s) {
    f64 wait = renderer_last_wait(s.renderer);
    s.wait_ema = s.wait_ema == 0.0 ? wait : s.wait_ema * 0.8 + wait * 0.2;
    f64 budget = (wait < s.wait_ema ? wait : s.wait_ema) - g_idle_margin;
    return g_idle && budget > 0.0002 ? budget : 0.0;
}

// Hand the renderer what the frame's ticks changed, then draw at the clock's
// interpolation point. False when the frame was not taken (its deadline passed first): it is
// wanted again shortly, and is not counted as drawn.
bool render_frame(Engine& engine, FrameLoopState& s) {
    // The size reaches the renderer at render rate, not tick rate: a frame presented at a
    // stale size during a live resize makes the compositor withhold the next frame.
    u32 w = s.window->width(), h = s.window->height();
    bool resized = w != s.presented_w || h != s.presented_h;
    if (resized) {
        renderer_resize(s.renderer, w, h);
        s.presented_w = w;
        s.presented_h = h;
    }
    // The other windows' sizes and whether they are seen, at render rate too.
    bool others = false;
    for (u32 i = 1; i < KV_WINDOWS; ++i) {
        HostWindow* o = s.others[i];
        if (!o || !o->is_open()) continue;
        others = true;
        if (s.other_tw[i] != s.other_w[i] || s.other_th[i] != s.other_h[i]) {
            f64 now = time_now(), due = s.other_sized_at[i] + kResizeEvery;
            if (now >= due) {
                renderer_surface_resize(s.renderer, i, s.other_tw[i], s.other_th[i]);
                s.other_w[i] = s.other_tw[i];
                s.other_h[i] = s.other_th[i];
                s.other_sized_at[i] = now;
            } else engine_want_frame_at(engine, due); // drawn at the size it has till then
        }
        if (o->visible() != s.other_seen[i]) {
            renderer_surface_visible(s.renderer, i, o->visible());
            s.other_seen[i] = o->visible();
        }
    }

    Array<SpriteDelta>* deltas = sprite_deltas(engine);
    if (deltas) {
        renderer_apply(s.renderer, deltas->span());
        s.deltas_in_window += deltas->len;
        deltas->clear();
    }

    // The camera as the last tick left it, at render rate: the view is the window's size
    // over the zoom, centered on the camera, rotated by it. Zoom 1 is one world unit per pixel.
    RenderView view;
    view.alpha       = engine.clock.alpha();
    view.clear_color = s.config.clear_color;
    if (s.window && s.window->transparent()) view.clear_color = color{0.0f, 0.0f, 0.0f, 0.0f}; // nothing: the desktop shows
    Camera2 cam;
    if (const Camera2* c = sprite_camera(engine)) cam = camera_resolve(engine, *c, w, h, view.alpha);
    view.view     = camera_view(cam, w, h);
    view.rotation = cam.rotation;
    // With other windows open, the main one is presented only when something of its own may
    // have changed (KR40: neither is presented while only the other changes): Continuous
    // pacing, its lists, a sprite (they move with the clock) or the last one gone, a size, the
    // first frames. Deltas alone are not: they come every tick, sprites or none. With no other
    // window open, every frame presents it, as before.
    if (others) {
        u64 v = renderer_ui_version(s.renderer, 0);
        u32 sprites = renderer_sprite_count(s.renderer);
        view.main_surface = s.window->visible() &&
                            (s.config.pacing == Pacing::Continuous || sprites || sprites != s.main_sprites || v != s.main_ui_version || resized || s.frames_drawn < 3);
        if (view.main_surface) { s.main_ui_version = v; s.main_sprites = sprites; }
        else ++s.main_skipped;
    }
    view.deadline = time_now() + kDeadlineTicks * engine.clock.tick_dt;
    // Beside other windows the main one's image is waited for a tick at most (KR67), so a
    // main window the compositor holds cannot hold them for the whole deadline.
    view.main_wait = others ? engine.clock.tick_dt : 0.0;
    renderer_render(s.renderer, view);
    RenderTimes rt = renderer_last_times(s.renderer);
    if (rt.surfaces_passed) {
        // Another window had no image ready (KR67): tried again soon, not waited for now.
        s.surfaces_passed += rt.surfaces_passed;
        s.surface_retry_at = time_now() + kRetrySurface;
        engine_want_frame_at(engine, s.surface_retry_at);
    }
    if (rt.not_taken) {
        ++s.not_taken;
        engine_want_frame_at(engine, time_now() + kRetryNotTaken);
    }
    if (rt.present >= kHeldRender) {
        ++s.held_off;
        s.no_frame_before = time_now() + kPresentBackoff * rt.present;
    }
    if (rt.total >= kHeldRender) {
        if (++s.held_renders <= kHeldLogged)
            KV_WARN("frameloop", "a render held the loop %.1f ms: fence %.1f, acquire %.1f, present %.1f, other windows %.1f%s",
                    rt.total * 1e3, rt.fence * 1e3, rt.acquire * 1e3, rt.present * 1e3, rt.surfaces * 1e3,
                    s.held_renders == kHeldLogged ? " (the rest are counted)" : "");
        RenderTimes& worst = s.held_worst;
        if (rt.total > worst.total) worst.total = rt.total;
        if (rt.fence > worst.fence) worst.fence = rt.fence;
        if (rt.acquire > worst.acquire) worst.acquire = rt.acquire;
        if (rt.present > worst.present) worst.present = rt.present;
        if (rt.surfaces > worst.surfaces) worst.surfaces = rt.surfaces;
    }
    RendererGpuStats gs = renderer_gpu_stats(s.renderer);
    if (gs.valid) {
        ++s.gpu_frames;
        s.gpu_sum += gs.frame_ms;
        s.gpu_sort += gs.sort_ms;
        s.gpu_draw += gs.draw_ms;
        s.gpu_overdraw += gs.overdraw;
        if (gs.frame_ms > s.gpu_worst) s.gpu_worst = gs.frame_ms;
    }
    return !rt.not_taken;
}

// A frame from inside an OS modal loop that holds platform_pump (platform_modal_frame: a
// live resize on macOS), with the window's queued events already on the bus: the ticks and
// the render, without the pump that is running further up the stack. Idle work, reports and
// the profiler's frame wait for the loop. The loop's clock is shared, so the frame after
// the resize does not see the resize as one long frame.
void modal_frame(void* user) {
    FrameLoopState& s = *(FrameLoopState*)user;
    Engine& engine = *s.engine;
    f64 now = time_now();
    f64 dt  = now - s.prev;
    s.prev = now;
    run_ticks(engine, &s, dt);
    engine_frame_cycle(engine, dt);
    ++s.modal_frames;
    if (render_frame(engine, s)) ++s.frames_drawn;
}

// The raw input as it is, byte for byte, for a memcmp after the pump to say whether any came.
// Not an assignment: that copies the members and may leave the padding (InputState ends in
// four bytes of it), and Android's clang did, so every pass read as input and a still
// window drew every frame there.
void input_snapshot(InputState& out, const InputState& raw) { memcpy((void*)&out, (const void*)&raw, sizeof out); }

// Pacing::OnDemand: whether this pass of the loop should tick and draw. The platform is
// pumped here; what it delivered, the window's size, I/O under way, a load being held for,
// a frame someone asked for, or a quarter second gone by, says yes.
constexpr f64 k_demand_heartbeat = 0.25, k_demand_poll = 0.004, k_demand_work = 0.008;
// A self-paced renderer's frames: a 60 Hz display's.
constexpr f64 k_self_pace_period = 1.0 / 60.0;
bool demand_frame(Engine& engine, FrameLoopState& s) {
    Input* in = platform_input(engine);
    InputState before;
    if (in) input_snapshot(before, in->raw);
    platform_pump(engine);
    bool want = engine.frame_wanted || engine.ticks_wanted || s.demand_tail > 0; // ticks come with frames here
    if (in && memcmp(&before, &in->raw, sizeof before) != 0) want = true;
    if (s.window && (s.window->width() != s.presented_w || s.window->height() != s.presented_h)) want = true;
    if (others_want(engine, s)) want = true; // another window's size, or lists set outside a frame
    // A completion to take or a request to hand over; a read on its way alone is waited for
    // (the idle wait holds the ring's descriptor while one is out), not drawn for.
    if (IoQueue* io = platform_io(engine))
        if (io->queued.len || io->tasks_pending || io->providers_pending || io->completed_count()) want = true;
    if (engine_holds(engine) & HoldLoading) want = true;
    if (engine_wake(engine)) want = true; // a module's socket had something (engine_add_waker)
    if (s.woke) want = true;              // a watched socket: a tick (with its frame), for the CLI's
    s.woke = false;
    f64 now = time_now();
    if (now - s.demand_last >= k_demand_heartbeat) want = true;
    if (engine.frame_due > 0.0 && now >= engine.frame_due) { want = true; engine.frame_due = 0.0; }
    if (!want) return false;
    // A few frames after anything, so what a tick changed reaches the screen.
    s.demand_tail = engine.frame_wanted || (in && memcmp(&before, &in->raw, sizeof before) != 0) ? 3 : s.demand_tail ? s.demand_tail - 1 : 0;
    engine.frame_wanted = false;
    s.demand_last = now;
    return true;
}

// How long till the clock has a tick's worth, in real seconds; the heartbeat when it will
// never have one (a rate or scale of 0).
f64 time_to_next_tick(const TickClock& c) {
    f64 scale = c.paused ? 1.0 : c.rate * c.scale;
    if (scale <= 0.0) return k_demand_heartbeat;
    f64 left = (c.tick_dt - c.accumulator) / scale;
    return left > 0.0 ? left : 0.0;
}

// KR26: how long a pass with nothing to do waits for the window: till the heartbeat, a
// frame asked for at a time (engine_want_frame_at), a waker's time (engine_want_wake_at),
// the next tick when ticks are wanted, or --run-seconds' end. No longer than a poll while
// I/O is under way, a load holds the sim, or a waker is registered whose sources do not
// wake the loop (engine_add_waker), which is asked only when the loop comes round.
f64 idle_wait_time(Engine& engine, FrameLoopState& s, f64 now, bool ticks) {
    f64 wait = s.demand_last + k_demand_heartbeat - now;
    if (ticks) {
        f64 t = time_to_next_tick(engine.clock);
        if (t < wait) wait = t;
    }
    if (engine.frame_due > 0.0 && engine.frame_due - now < wait) wait = engine.frame_due - now;
    f64 end = s.run_start + s.config.run_seconds - now; // once passed, the next run_time_check fires it
    if (s.config.run_seconds >= 0.0 && !s.timer_fired && end > 0.0 && end < wait) wait = end;
    // The wakers' time, and a poll's length while something can only be found by asking
    // (a waker not watched, a read the pump has yet to move): the platform's answer, which
    // a tool's loop waits by too. A load holding the sim is polled for as well.
    wait = platform_idle_time(engine, wait);
    bool poll = (engine_holds(engine) & HoldLoading) != 0;
    if (engine.wakers_polled && !s.waker_said) {
        KV_INFO("frameloop", "%u waker%s registered that the platform does not watch: an idle wait is a %.0f ms poll", engine.wakers_polled,
                engine.wakers_polled == 1 ? "" : "s", k_demand_poll * 1e3);
        s.waker_said = true;
    }
    if (poll && wait > k_demand_poll) wait = k_demand_poll;
    return wait > 0.0 ? wait : 0.0;
}

// Pacing::Decoupled, and every pacing while the window is hidden: one pass of the loop.
// True when this pass should draw: the loop's body then ticks and draws as for any frame.
// Otherwise the pass has ticked (a module wants ticks, I/O or Work is pending, the
// heartbeat; every tick, with `tick_always`, which is Continuous hidden) or slept, and drawn
// nothing. A hidden window is never drawn (KR21); the first pass it is seen again draws.
// The platform is pumped here.
bool decoupled_pass(Engine& engine, FrameLoopState& s, bool& slept, bool tick_always) {
    Input* in = platform_input(engine);
    InputState before;
    if (in) input_snapshot(before, in->raw);
    platform_pump(engine);
    f64 now = time_now();
    bool shown = any_shown(s); // any window: one seen is drawn, the hidden ones skipped
    bool input = in && memcmp(&before, &in->raw, sizeof before) != 0;
    bool draw  = engine.frame_wanted || input || s.demand_tail > 0 || (engine_holds(engine) & HoldLoading);
    if (shown && s.was_hidden) draw = true; // seen again: what it missed
    s.was_hidden = !shown;
    if (s.window && (s.window->width() != s.presented_w || s.window->height() != s.presented_h)) draw = true;
    if (others_want(engine, s)) draw = true;
    bool due = engine.frame_due > 0.0 && now >= engine.frame_due;
    if (due) draw = true;
    if (engine_wake(engine)) draw = true; // a module's socket had something (engine_add_waker)
    // A present that blocked holds off the next frame (KR45): what is wanted now is wanted
    // then, and the passes till then tick alone.
    if (draw && shown && now < s.no_frame_before) {
        engine.frame_wanted = false;
        engine.frame_due    = s.no_frame_before;
        draw = false;
    } else if (due) engine.frame_due = 0.0;
    if (draw && shown) {
        s.demand_tail = input ? 1 : s.demand_tail ? s.demand_tail - 1 : 0; // the frame after input's, for what it changed
        engine.frame_wanted = false;
        s.woke = false; // the frame's ticks read what woke it
        s.demand_last = now;
        return true;
    }
    IoQueue* io = platform_io(engine);
    // A read on the ring alone is not busy: the idle wait holds the ring's descriptor (where
    // it has one) and ends when the read lands.
    bool io_busy = io && (io->queued.len || io->tasks_pending || io->providers_pending || io->completed_count() ||
                          (io->in_flight && !os_handle_open(io->wake_handle())));
    // A watched socket's wake: a tick, so a system that reads it in the Input phase (the
    // CLI's) sees what came without waiting for the heartbeat.
    bool tick = tick_always || engine.ticks_wanted || io_busy || engine_work_pending(engine) || s.woke || now - s.demand_last >= k_demand_heartbeat;
    s.woke = false;
    if (!tick) {
        s.woke = platform_wait(engine, idle_wait_time(engine, s, now, false)) == PlatformWoken::Wake;
        slept = true;
        return false;
    }
    // Ticks and a slice of Work, no frame. Woken from sleep: a tick's worth, as below.
    f64 dt = slept ? engine.clock.tick_dt : now - s.prev;
    s.prev = now;
    slept = false;
    s.demand_last = now;
    u32 ran = run_ticks(engine, &s, dt);
    s.ticks_alone += ran;
    if (ran && renderer_sprite_count(s.renderer)) engine_want_frame(engine); // only a frame's extract can tell what they moved
    if (engine_work_pending(engine)) engine_work(engine, k_demand_work);
    if (engine_work_pending(engine)) return false;
    // Till the next tick is due while ticks are wanted, else as long as nothing is (a
    // poll's length while I/O is): woken from that, the next tick is a tick's worth.
    bool ticks = engine.ticks_wanted || tick_always;
    f64 wait = engine.frame_wanted && shown ? 0.0 : idle_wait_time(engine, s, time_now(), ticks);
    if (wait > 0.0) {
        s.woke = platform_wait(engine, wait) == PlatformWoken::Wake;
        if (!ticks) slept = true;
    }
    return false;
}

// The display is held on while the game is being played: its window shown and focused under
// continuous pacing (engine slice 14, KR47). A game paused in the background, a player on
// demand or decoupled, keeps nothing awake unless it asks (platform_keep_awake).
void hold_display(Engine& engine, FrameLoopState& s) {
    bool want = s.config.pacing == Pacing::Continuous && s.window && s.window->visible() && s.window->focused();
    if (want == (s.display_hold.id != 0)) return;
    if (want) {
        char why[96];
        format(why, sizeof why, "%s is being played", s.config.title && s.config.title[0] ? s.config.title : "A game");
        s.display_hold = platform_keep_awake(engine, KeepAwake::Display, why);
    } else {
        platform_release_awake(engine, s.display_hold);
        s.display_hold = AwakeHold{};
    }
}

// --run-seconds: ExitRequested (Timer) once the run has lasted that long.
void run_time_check(FrameLoopState& s, f64 start) {
    if (s.config.run_seconds >= 0.0 && !s.timer_fired && time_now() - start >= s.config.run_seconds) {
        KV_INFO("frameloop", "run time reached");
        s.timer_fired = true;
    }
}

void run(Engine& engine, FrameLoopState& s) {
    f64 start = time_now();
    s.run_start = start;
    s.engine = &engine;
    s.prev   = start;
    f64 next_report = start + (f64)s.config.report_every_seconds;
    u32 frames_in_window = 0;
    // The report's deltas are a mean over its frames: one frame's count is 0 whenever no
    // tick ran in it, which at 120 Hz is every other frame.
    auto deltas_per_frame = [&]() { return frames_in_window ? (u32)(s.deltas_in_window / frames_in_window) : 0u; };
    bool collecting = prof_enabled();
    platform_modal_frame(engine, modal_frame, &s);

    bool on_demand = s.config.pacing == Pacing::OnDemand;
    bool decoupled = s.config.pacing == Pacing::Decoupled;
    bool slept = false;
    while (!engine.quit_requested) {
        // Hidden, under any pacing: ticks as the pacing would have them, and no frame. Every
        // window hidden: one seen is drawn (the main one hidden is left as it is).
        bool hidden = !any_shown(s);
        if (hidden) ++s.hidden_passes;
        hold_display(engine, s);
        // A present that blocked holds off the next frame under any pacing: decided as decoupled
        // pacing decides it till then, ticking as the pacing would.
        bool held = time_now() < s.no_frame_before;
        bool decided = decoupled || hidden || held;
        if (decided && !decoupled_pass(engine, s, slept, (hidden || held) && s.config.pacing == Pacing::Continuous)) {
            run_time_check(s, start);
            continue;
        }
        if (on_demand && !decided && !demand_frame(engine, s)) {
            if (engine_work_pending(engine)) {
                // Nothing to draw and work to do: the ticks owed and a slice of Work, no frame.
                f64 now = time_now();
                f64 dt = slept ? engine.clock.tick_dt : now - s.prev;
                s.prev = now;
                slept = false;
                // Ticks that ran may have moved sprites, which only a frame's extract can tell.
                if (run_ticks(engine, &s, dt) && renderer_sprite_count(s.renderer)) engine_want_frame(engine);
                engine_work(engine, k_demand_work);
                continue;
            }
            s.woke = platform_wait(engine, idle_wait_time(engine, s, time_now(), false)) == PlatformWoken::Wake;
            slept = true;
            run_time_check(s, start);
            continue;
        }
        // Self-paced: not before a display period since the last frame began, the time
        // till then given to the Work cycle if it has any, else slept.
        if (s.self_paced && s.last_frame_start > 0.0) {
            f64 due = s.last_frame_start + k_self_pace_period;
            if (engine_work_pending(engine) && due - time_now() > g_idle_margin) {
                f64 used = engine_work(engine, due - time_now() - g_idle_margin);
                if (used > 0.0) { s.work_total += used; ++s.work_frames; }
            }
            f64 left = due - time_now();
            if (left > 0.0) {
                KV_ZONE_WAIT("pace");
                time_sleep(left);
            }
        }
        f64 now = time_now();
        f64 dt  = now - s.prev;
        s.prev = now;
        // Woken from sleep: a tick's worth, so input is sampled now and the time asleep
        // is not run as a burst of ticks.
        if (slept) { dt = engine.clock.tick_dt; slept = false; }

        if (collecting) prof_frame(engine.frame_count);
        {
            KV_ZONE("pump");
            platform_pump(engine);
        }
        // Continuous pacing never idles, so what an idle wait does is done here, once a pass:
        // each waker asked (a watch restated, wake_due cleared, as under every pacing; a frame
        // is coming anyway, so its answer is not needed) and the standing members that closed
        // let go (Events slice 1, EV7).
        if (s.config.pacing == Pacing::Continuous && !decided) {
            (void)engine_wake(engine);
            platform_members_tend(engine);
        }
        f64 t_pumped = time_now();
        bool loading = (engine_holds(engine) & HoldLoading) != 0;
        u32 ran = run_ticks(engine, &s, dt);
        if (!loading) g_shot_ticks += ran; // the ticks a script counts: not the ones a load held, which follow the disk
        f64 t_ticked = time_now();
        // The Work cycle in the time before the frame is due:
        // with work to do, until the frame's deadline (the period less what this frame has
        // spent, what the render will cost the CPU and the margin); without, the slack:
        // the time the renderer waited last frame. At least one cycle either way.
        {
            f64 budget = work_slack(s);
            if (g_idle && engine_work_pending(engine)) {
                f64 deadline = s.period - (time_now() - now) - s.render_cpu - g_idle_margin;
                if (deadline > budget) budget = deadline;
            }
            f64 used = engine_work(engine, budget);
            if (used > 0.0) { s.work_total += used; ++s.work_frames; }
        }
        {
            KV_ZONE("render");
            // A tick is the same moment in every run, where a frame is not.
            bool shot = g_shot_tick ? !g_shot_taken && g_shot_ticks >= g_shot_tick : engine.frame_count == g_shot_frame;
            if (g_shot_path && shot) { renderer_screenshot(s.renderer, g_shot_path); g_shot_taken = true; }
            if (!g_cli_shot.empty()) { renderer_screenshot(s.renderer, g_cli_shot.c_str()); g_cli_shot.free(); }
            if (g_check_sort && engine.frame_count % 30 == 10) renderer_check_sort(s.renderer);
            engine_frame_cycle(engine, dt); // presentation: once for the frame about to be drawn
            f64 r0 = time_now();
            if (render_frame(engine, s)) ++s.frames_drawn;
            f64 cpu = time_now() - r0 - renderer_last_wait(s.renderer);
            s.render_cpu = s.render_cpu * 0.9 + (cpu > 0.0 ? cpu : 0.0) * 0.1;
            if (s.last_frame_start > 0.0) {
                f64 p = now - s.last_frame_start;
                if (p > 0.0 && p < 0.1) s.period = s.period * 0.9 + p * 0.1;
            }
            s.last_frame_start = now;
        }
        f64 t_rendered = time_now();
        ++frames_in_window;
        if (collecting) prof_collect(); // the frame's records: summary, trace, and the kept frame

        if (g_hitch_ms > 0.0 && (t_rendered - now) * 1e3 >= g_hitch_ms) {
            KV_WARN("frameloop", "[%11.3f] hitch ended: pump %.1f ms, ticks %.1f ms, render %.1f ms",
                    wayland_debug_stamp(), (t_pumped - now) * 1e3, (t_ticked - t_pumped) * 1e3,
                    (t_rendered - t_ticked) * 1e3);
            if (collecting) prof_log_frame(prof_ticks_from_ms(0.1)); // the whole frame's tree
        }
        if (s.config.report_every_seconds && now >= next_report) {
            const MemSample& mem = mem_last_sample();
            char scaled[32] = "";
            if (engine.clock.scale != 1.0) format(scaled, sizeof scaled, " (time scale %.2f)", engine.clock.scale);
            KV_INFO("frameloop", "%u fps, tick %llu%s, alpha %.2f, %u sprites, %u deltas/frame, %ux%u, %s, %llu KB live, work %.1f ms/frame on %llu",
                    frames_in_window, (unsigned long long)engine.clock.tick_count, scaled, engine.clock.alpha(),
                    renderer_sprite_count(s.renderer), deltas_per_frame(), s.window->width(), s.window->height(),
                    s.window->focused() ? "focused" : "unfocused",
                    (unsigned long long)((mem.live_bytes + mem.committed_bytes) / 1024),
                    s.work_frames ? s.work_total / (f64)s.work_frames * 1e3 : 0.0, (unsigned long long)s.work_frames);
            if (s.gpu_frames) {
                f64 n = (f64)s.gpu_frames;
                // Overdraw needs fragment counts, which Metal does not give: no number, not 0.
                if (s.gpu_overdraw > 0.0)
                    KV_INFO("frameloop", "gpu %.3f ms/frame (worst %.3f): sort %.3f, draw %.3f; overdraw %.2f", s.gpu_sum / n, s.gpu_worst, s.gpu_sort / n,
                            s.gpu_draw / n, s.gpu_overdraw / n);
                else
                    KV_INFO("frameloop", "gpu %.3f ms/frame (worst %.3f): sort %.3f, draw %.3f", s.gpu_sum / n, s.gpu_worst, s.gpu_sort / n, s.gpu_draw / n);
                s.gpu_frames = 0;
                s.gpu_sum = s.gpu_worst = s.gpu_sort = s.gpu_draw = s.gpu_overdraw = 0.0;
            }
            if (g_overlay) {
                char line[96];
                format(line, sizeof line, "%u fps  tick %llu  %u sprites  %u deltas", frames_in_window,
                         (unsigned long long)engine.clock.tick_count, renderer_sprite_count(s.renderer), deltas_per_frame());
                overlay_set(engine, s, 0, line);
                format(line, sizeof line, "%llu KB live  work %.1f ms%s", (unsigned long long)((mem.live_bytes + mem.committed_bytes) / 1024),
                         s.work_frames ? s.work_total / (f64)s.work_frames * 1e3 : 0.0, engine.clock.paused ? "  PAUSED" : "");
                overlay_set(engine, s, 1, line);
                u32 shown = 0;
                if (g_prof_report) {
                    ProfStat top[kOverlayLines - 2];
                    u32 frames = 1;
                    u32 n = prof_top(top, &frames);
                    for (; shown < n; ++shown) {
                        format(line, sizeof line, "%-28.28s %6.3f ms", top[shown].name, prof_ms(top[shown].wall) / frames);
                        overlay_set(engine, s, 2 + shown, line);
                    }
                }
                for (u32 i = 2 + shown; i < kOverlayLines; ++i) overlay_set(engine, s, i, "");
            }
            s.work_total = 0.0;
            s.work_frames = 0;
            if (g_prof_report) prof_log_summary(10);
            frames_in_window = 0;
            s.deltas_in_window = 0;
            next_report += (f64)s.config.report_every_seconds;
        }
        run_time_check(s, start);
    }
    platform_modal_frame(engine, nullptr, nullptr);
    platform_surface_hook(engine, nullptr, nullptr); // the renderer goes down before the window does
    platform_release_awake(engine, s.display_hold);
    s.display_hold = AwakeHold{};
    if (s.modal_frames) KV_INFO("frameloop", "%llu frames ran inside live resizes", (unsigned long long)s.modal_frames);
    if (s.held_off)
        KV_INFO("frameloop", "%llu presents blocked %.0f ms or more and held off the next frame %.0f times as long",
                (unsigned long long)s.held_off, kHeldRender * 1e3, kPresentBackoff);
    if (s.not_taken)
        KV_INFO("frameloop", "%llu frames not taken: no image from the display within %.0f ticks, each tried again after %.0f ms",
                (unsigned long long)s.not_taken, kDeadlineTicks, kRetryNotTaken * 1e3);
    if (s.surfaces_passed)
        KV_INFO("frameloop", "%llu draws of other windows passed over: no image ready, each tried again after %.0f ms",
                (unsigned long long)s.surfaces_passed, kRetrySurface * 1e3);
    if (s.held_renders) {
        const RenderTimes& w = s.held_worst;
        KV_INFO("frameloop", "%llu renders held the loop %.0f ms or more; the worst: %.1f ms, fence %.1f, acquire %.1f, present %.1f, other windows %.1f",
                (unsigned long long)s.held_renders, kHeldRender * 1e3, w.total * 1e3, w.fence * 1e3, w.acquire * 1e3, w.present * 1e3, w.surfaces * 1e3);
    }
    if (s.config.pacing != Pacing::Continuous || s.hidden_passes) {
        PlatformWaits w = platform_waits(engine);
        KV_INFO("frameloop", "%llu frames drawn, %llu ticks, %llu of them without a frame; %llu waits over %.1f s, ended by the window %llu, "
                "a wake %llu, the time %llu",
                (unsigned long long)s.frames_drawn, (unsigned long long)engine.clock.tick_total, (unsigned long long)s.ticks_alone,
                (unsigned long long)w.waits, time_now() - start, (unsigned long long)w.window, (unsigned long long)w.woken,
                (unsigned long long)w.timed);
    }
}

// `screenshot FILE`: the next frame drawn, as a PPM.
void cli_screenshot(CliContext& ctx, Span<const char* const> args) {
    if (args.len != 1 || !args[0][0]) { ctx.fail("screenshot FILE"); return; }
    g_cli_shot.set(args[0]);
    ctx.print("the next frame goes to %s", args[0]);
}

constinit const CliCommandDesc k_commands[] = {
    {.name = "screenshot", .help = "FILE: the next frame drawn, as a PPM", .fn = cli_screenshot},
};

} // namespace

KV_MODULE_DEFINE(frameloop_module) = {
    .name    = "frameloop",
    .events  = k_events,
    .ktables  = k_ktables,
    .systems = k_systems,
    .handlers = k_handlers,
    .commands = k_commands,
    .startup = frameloop_startup,
    .memory  = {.reserve = 64 * 1024},
};

const FrameLoopConfig& frameloop_config(Engine& e) {
    FrameLoopState* s = engine_module_state_as<FrameLoopState>(e, "frameloop");
    return s ? s->config : g_config;
}

HostWindow* frameloop_open_window(Engine& e, const WindowDesc& desc) {
    FrameLoopState* s = engine_module_state_as<FrameLoopState>(e, "frameloop");
    if (!s || !s->renderer) { KV_ERROR("frameloop", "another window needs the frame loop up, with its renderer"); return nullptr; }
    WindowDesc d = desc;
    d.surface = (WindowSurface)renderer_window_surface(); // made for the backend that draws, as the main one
    d.vsync = s->config.vsync;
    HostWindow* w = platform_open_window(e, d);
    if (!w) return nullptr;
    // The CPU renderer draws into a HostWindow's software frame; a GPU backend takes its handle.
    void* native = renderer_surface() == RendererSurface::Software ? (void*)w : w->native_handle();
    if (!renderer_surface_add(s->renderer, w->id(), native, w->width(), w->height(), w->transparent())) {
        platform_close_window(e, w);
        return nullptr;
    }
    s->others[w->id()] = w;
    s->other_w[w->id()] = s->other_tw[w->id()] = w->width();
    s->other_h[w->id()] = s->other_th[w->id()] = w->height();
    s->other_seen[w->id()] = true;
    engine_want_frame(e);
    return w;
}

void frameloop_close_window(Engine& e, HostWindow* w) {
    FrameLoopState* s = engine_module_state_as<FrameLoopState>(e, "frameloop");
    if (!s || !w || w->id() == 0 || s->others[w->id()] != w) return;
    renderer_surface_remove(s->renderer, w->id());
    s->others[w->id()] = nullptr;
    platform_close_window(e, w);
}

u64 frameloop_main_skipped(Engine& e) {
    FrameLoopState* s = engine_module_state_as<FrameLoopState>(e, "frameloop");
    return s ? s->main_skipped : 0;
}

void frameloop_set_config(const FrameLoopConfig& config) { g_config = config; }

void frameloop_add_modules(Span<const ModuleDesc* const> modules, void (*release)(void* user), void* user) {
    for (const ModuleDesc* m : modules) {
        if (g_added_count == KV_COUNTOF(g_added)) { KV_ERROR("frameloop", "frameloop_add_modules: more than %u modules added", KV_COUNTOF(g_added)); break; }
        g_added[g_added_count++] = m;
    }
    g_added_release = release;
    g_added_user    = user;
}

void frameloop_step(Engine& e, f64 dt) {
    platform_pump(e);
    FrameLoopState* s = engine_module_state_as<FrameLoopState>(e, "frameloop");
    run_ticks(e, s, dt);
    if (s) render_frame(e, *s);
}

bool frameloop_flag(Engine& e, const char* flag) {
    u32 f = game_flag(frameloop_config(e), flag);
    return f && (g_flags_given >> (f - 1)) & 1;
}

const char* frameloop_option(Engine& e, const char* option, u32 index) {
    u32 o = game_option(frameloop_config(e), option);
    if (!o) return nullptr;
    for (u32 i = 0; i < g_option_count; ++i)
        if (g_options[i].option == o - 1 && index-- == 0) return g_options[i].value;
    return nullptr;
}

namespace {

// The whole run: frameloop_main's, through platform_app_main (on iOS, from inside the
// application once it has launched).
int frameloop_run(int argc, char** argv, void*) {
    if (!parse_options(argc, argv, g_config)) return 2;

    // The profiler records when something will read it: a trace, the report, or a hitch dump.
    if (g_trace_path || g_prof_report || g_hitch_ms > 0.0) {
        if (!KV_PROFILE) KV_WARN("frameloop", "the profiler exists in dev builds only");
        prof_enable(true);
        os_thread_name("main");
        if (g_hitch_ms > 0.0) prof_keep_frame(true);
        if (g_trace_path) prof_trace_open(g_trace_path);
    }
    cli_configure(g_cli);
    // The executable's name, for <exe>.kpak: argv[0] after its last separator ('\' too,
    // on Windows), less a ".exe" (Windows names executables that way; the pack does not).
    static char exe_name[128];
    const char* name = argv[0];
    for (const char* p = argv[0]; *p; ++p) if (*p == '/' || *p == '\\') name = p + 1;
    format(exe_name, sizeof exe_name, "%s", name);
    usize len = strlen(exe_name);
    if (len > 4 && (exe_name[len - 4] == '.') && (exe_name[len - 3] | 0x20) == 'e' && (exe_name[len - 2] | 0x20) == 'x' &&
        (exe_name[len - 1] | 0x20) == 'e')
        exe_name[len - 4] = 0;
    g_mounts.exe_name = exe_name;
    if (!replay_open(exe_name, apply_game_arg)) return 2;
    platform_configure_mounts(g_mounts);
    Engine engine;
    engine.hash_ticks   = g_hash_ticks;
    engine.hash_systems = g_hash_systems;
    engine.trace.print  = g_trace_events;
    engine.threads      = g_threads;
    engine.early_reads  = g_early_reads;
    if (g_trace_events && !KV_DEV) KV_WARN("frameloop", "--trace-events: the event trace exists in dev builds only");
    // The game's capacities, then the command line's (a later entry for a ktable wins).
    EngineConfig engine_config = g_config.engine;
    if (g_capacity_count) {
        for (const KTableCapacity& kc : g_config.engine.capacities)
            if (g_capacity_count < KV_COUNTOF(g_capacities)) {
                memmove(g_capacities + 1, g_capacities, sizeof(KTableCapacity) * g_capacity_count);
                g_capacities[0] = kc;
                ++g_capacity_count;
            }
        engine_config.capacities = Span<const KTableCapacity>(g_capacities, g_capacity_count);
    }
#if KV_DEV
    if (dev_spike_hunting())
        KV_INFO("frameloop", "spike hunt: no memory fills or poison, no guard pages, no event emitters noted; checks, counters and the profiler as ever");
#endif
    // The linked modules, then the ones a host added (frameloop_add_modules).
    const ModuleDesc* list[256];
    u32 list_count = 0;
    for (const ModuleDesc* m : kv_module_list()) if (list_count < KV_COUNTOF(list)) list[list_count++] = m;
    for (u32 i = 0; i < g_added_count; ++i) if (list_count < KV_COUNTOF(list)) list[list_count++] = g_added[i];
    if (!engine_init(engine, Span<const ModuleDesc* const>(list, list_count), engine_config)) {
        release_added();
        names_shutdown();
        mem_shutdown();
        return 1;
    }
    if (g_rate > 0.0) {
        engine_rate(engine, g_rate);
        KV_INFO("frameloop", "rate %g", g_rate);
    }
    FrameLoopState* s = engine_module_state_as<FrameLoopState>(engine, "frameloop");
    if (s) {
        io_warn_blocking_in_ticks(true); // paced from here: a system that blocks is told (dev builds)
        run(engine, *s);
        io_warn_blocking_in_ticks(false);
    }
    replay_finish(engine);
    engine_shutdown(engine);
    release_added();
    if (prof_enabled()) { prof_collect(); if (g_prof_report) prof_log_summary(10); }
    prof_shutdown();
    names_shutdown();
    mem_shutdown();
    return 0;
}

} // namespace

int frameloop_main(int argc, char** argv, const FrameLoopConfig& config) {
    g_config = config;
    return platform_app_main(argc, argv, frameloop_run, nullptr);
}

} // namespace kv
