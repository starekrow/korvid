// hello_cpp: examples/hello, by someone who reaches for the standard library first. The
// game is the same: one sprite, the blob, in a ktable of its own. The arrow keys steer it;
// Space pulses it large and orange for a third of a second; every key that goes down is
// logged.
//
// What differs from examples/hello is the dialect, not the engine: rows are a filtered
// range, a tick is a std::chrono::duration, the log is std::format (into a buffer on the
// stack: no heap), a concept says what the two events share, and the engine's enums are
// taught to format themselves. What the game takes from the engine it holds in owners:
// an asset scope and the blob's row are each a move-only Owned<>, members of a Game built
// in the module's arena at startup and destroyed at shutdown, so the row goes, then the
// material it was drawn with, with nothing written to say so. The engine's tables stay C arrays and its registration
// macros stay macros, because that is what kv::Span and the name language take.
#include "korvid/hello_cpp/module.h"
#include "korvid/asset/scope.h"
#include "korvid/asset_render/material.h"
#include "korvid/core/arena.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/math/fields.h"
#include "korvid/platform_hid/actions.h"
#include "korvid/platform_hid/events.h"
#include "korvid/sprite/sprite.h"
#include "korvid/sprite/transform2.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <concepts>
#include <format>
#include <functional>
#include <memory>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <utility>

// ---- the engine's enums, as std::format prints them ----------------------------------

template <>
struct std::formatter<kv::ExitReason> : std::formatter<std::string_view> {
    auto format(kv::ExitReason reason, std::format_context& ctx) const {
        using enum kv::ExitReason;
        constexpr auto name = [](kv::ExitReason r) -> std::string_view {
            switch (r) {
                case Escape:       return "Escape";
                case WindowClosed: return "window closed";
                case Timer:        return "timer";
            }
            return "unknown";
        };
        return std::formatter<std::string_view>::format(name(reason), ctx);
    }
};

template <>
struct std::formatter<kv::Key> : std::formatter<std::string_view> {
    auto format(kv::Key key, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(kv::key_name(key), ctx);
    }
};

namespace hello_cpp {
namespace {

// ---- units ---------------------------------------------------------------------------

// The sim runs at 60 Hz, so a tick is a duration like any other.
using ticks = std::chrono::duration<kv::u64, std::ratio<1, 60>>;

struct Extent { kv::u32 width, height; };
struct Look   { kv::color tint; kv::f32 size; };

inline constexpr Extent  window{.width = 960, .height = 540};
inline constexpr kv::f32 speed = 360.0f; // world units (pixels) a second
inline constexpr ticks   pulse_length{20};
inline constexpr Look    at_rest{.tint = {0.35f, 0.75f, 1.0f, 1.0f}, .size = 128.0f}; // the 64-pixel ball, twice
inline constexpr Look    excited{.tint = {1.0f, 0.55f, 0.15f, 1.0f}, .size = 192.0f};
// The field is the window's size at the start: the sim doesn't read the window.
inline constexpr kv::vec2 half_field{static_cast<kv::f32>(window.width) / 2, static_cast<kv::f32>(window.height) / 2};

static_assert(pulse_length < std::chrono::seconds{1});

// ---- what the blob is, and what happens to it ----------------------------------------

constinit kv::u32 g_blob = 0;

struct Pulsed { kv::Handle blob; };
struct Calm   { kv::Handle blob; };

// An event the engine can carry that is about one blob.
template <typename E>
concept BlobEvent = std::is_trivially_copyable_v<E> && requires(const E& e) {
    { e.blob } -> std::convertible_to<kv::Handle>;
};

// ---- owners --------------------------------------------------------------------------

// An engine handle with one owner: released once, when the last holder of it goes. Move
// only. `release` is how the engine takes this kind of handle back.
template <auto release>
    requires std::invocable<decltype(release), kv::Engine&, kv::Handle>
class Owned {
public:
    Owned() = default;
    Owned(kv::Engine& engine, kv::Handle handle) noexcept : engine_{&engine}, handle_{handle} {}
    Owned(Owned&& other) noexcept
        : engine_{std::exchange(other.engine_, nullptr)}, handle_{std::exchange(other.handle_, {})} {}
    auto operator=(Owned&& other) noexcept -> Owned& {
        Owned{std::move(other)}.swap(*this);
        return *this;
    }
    Owned(const Owned&) = delete;
    auto operator=(const Owned&) -> Owned& = delete;
    ~Owned() {
        if (*this) release(*engine_, handle_);
    }

    [[nodiscard]] explicit operator bool() const noexcept { return engine_ != nullptr && !handle_.is_null(); }
    [[nodiscard]] auto get() const noexcept -> kv::Handle { return handle_; }
    auto swap(Owned& other) noexcept -> void {
        std::swap(engine_, other.engine_);
        std::swap(handle_, other.handle_);
    }

private:
    kv::Engine* engine_ = nullptr;
    kv::Handle  handle_{};
};

// A set of asset references: what was loaded into it lives until it goes.
using AssetScope = Owned<[](kv::Engine& engine, kv::Handle scope) { kv::asset_scope_release(engine, scope); }>;
// The blob's row in its ktable.
using Blob = Owned<[](kv::Engine& engine, kv::Handle row) { kv::engine_ktable(engine, g_blob)->destroy(row); }>;

// The module's state. Members go in reverse: the blob, then the scope its material is in.
struct Game {
    AssetScope assets;
    Blob       blob;
};

// ---- helpers -------------------------------------------------------------------------

// One log line, formatted on the stack: std::format's checking, none of its allocation.
template <typename... Args>
auto say(std::format_string<Args...> fmt, Args&&... args) -> void {
    auto line = std::array<char, 160>{};
    std::format_to_n(line.begin(), line.size() - 1, fmt, std::forward<Args>(args)...);
    KV_INFO("hello_cpp", "%s", line.data());
}

// The indices of a ktable's live rows.
[[nodiscard]] auto alive(const kv::KTableRows& rows) {
    return std::views::iota(kv::u32{0}, rows.rows()) | std::views::filter([rows](kv::u32 i) { return rows.alive(i); });
}

// Every blob the events name takes the look. For handlers that write ".blob.Sprite".
template <BlobEvent E>
auto dress(kv::TickContext& ctx, kv::Span<const E> events, const Look& look) -> void {
    static const auto sprite_column = ctx.column_id(".blob.Sprite");
    auto sprites = ctx.write<kv::Sprite>(sprite_column);
    for (const auto& event : events) {
        auto& sprite = sprites[event.blob.index()];
        sprite.tint  = look.tint;
        sprite.size  = {look.size, look.size};
    }
}

// ---- systems -------------------------------------------------------------------------

// Phase Sim: the blob goes where "move" points, and stays in the field. Space emits Pulsed.
auto steer(kv::TickContext& ctx) -> void {
    static const auto actions_id = ctx.resource_id("input.actions");
    const auto& actions = *ctx.resource<const kv::InputActions>(actions_id);
    static const auto move_id = actions.find("move"), pulse_id = actions.find("pulse");

    const auto step    = kv::action_axis(actions, move_id) * (speed * static_cast<kv::f32>(ctx.dt));
    const auto pulsing = kv::action_pressed(actions, pulse_id);
    const auto blobs   = ctx.rows(g_blob);
    auto transforms    = blobs.col<kv::Transform2>();
    for (const auto row : alive(blobs)) {
        auto& at = transforms[row].position;
        at += step;
        at.x = std::clamp(at.x, -half_field.x, half_field.x);
        at.y = std::clamp(at.y, -half_field.y, half_field.y);
        if (pulsing) ctx.emit(Pulsed{blobs.handle_at(row)});
    }
}

// ---- handlers ------------------------------------------------------------------------

// Phase Sim, after steer: large and orange now, back to rest when pulse_length is up.
auto on_pulsed(kv::TickContext& ctx, kv::Span<const Pulsed> pulses) -> void {
    dress(ctx, pulses, excited);
    std::ranges::for_each(pulses, [&ctx](const Pulsed& pulse) {
        ctx.schedule_in(Calm{pulse.blob}, pulse_length.count());
        say("tick {}: pulse, for {}", ctx.tick, std::chrono::round<std::chrono::milliseconds>(pulse_length));
    });
}

// Phase Input, at the start of the tick the timer is due.
auto on_calm(kv::TickContext& ctx, kv::Span<const Calm> calms) -> void {
    dress(ctx, calms, at_rest);
    std::ranges::for_each(calms, [&ctx](const Calm&) { say("tick {}: calm", ctx.tick); });
}

// Phase Input: every key that went down, as the window delivered it.
auto on_key(kv::TickContext& ctx, kv::Span<const kv::KeyDown> keys) -> void {
    for (const auto& down : keys | std::views::filter(std::not_fn(&kv::KeyDown::repeat)))
        say("tick {}: key {}", ctx.tick, down.key);
}

// Phase Sim: the window closed, Escape, or --run-seconds ran out. Nothing to save: quit.
auto on_exit(kv::TickContext& ctx, kv::Span<const kv::ExitRequested> exits) -> void {
    say("exit requested ({})", exits[0].reason);
    kv::engine_request_quit(*ctx.engine);
}

// ---- the tables ----------------------------------------------------------------------
// C arrays: kv::Span is made from one, and the engine reads them before main.

constinit const kv::KTableDesc k_ktables[] = {
    {.name = ".blob", .components = "Transform2, Sprite", .capacity = 1, .id = &g_blob},
};

constinit const kv::FieldDesc k_pulsed_fields[] = {KV_FIELDS(Pulsed, blob)};
constinit const kv::FieldDesc k_calm_fields[]   = {KV_FIELDS(Calm, blob)};
constinit const kv::EventTypeDesc k_events[] = {
    KV_EVENT_EX(Pulsed, k_pulsed_fields, 0),
    KV_EVENT_EX(Calm, k_calm_fields, 0),
};

constinit const kv::InputActionDesc k_actions[] = {
    {"move",  kv::ActionKind::Axis2,  "keys Up Down Left Right, keys W S A D, stick left, dpad"},
    {"pulse", kv::ActionKind::Button, "key Space, pad South"},
};

constinit const kv::SystemDesc k_systems[] = {
    {.name = ".steer", .phase = kv::Phase::Sim, .fn = steer, .reads = "input.actions, .blob.@alive",
     .writes = ".blob.Transform2", .emits = "Pulsed"},
};

constinit const kv::HandlerDesc k_handlers[] = {
    {.name = ".on_pulsed", KV_ON(Pulsed, on_pulsed), .phase = kv::Phase::Sim, .writes = ".blob.Sprite"},
    {.name = ".on_calm", KV_ON(Calm, on_calm), .phase = kv::Phase::Input, .writes = ".blob.Sprite"},
    {.name = ".on_key", KV_ON(kv::KeyDown, on_key), .phase = kv::Phase::Input},
    {.name = ".on_exit", KV_ON(kv::ExitRequested, on_exit), .phase = kv::Phase::Sim},
};

// ---- startup and shutdown -----------------------------------------------------------

auto startup(kv::Engine& engine, kv::ModuleInstance& self) -> bool {
    if (!kv::input_actions(engine, k_actions)) return false;

    // Locals own what is made here, so every early return below gives it all back.
    auto assets = AssetScope{engine, kv::asset_scope_create(engine, "hello_cpp")};
    if (!assets) return false;
    const auto  ball     = kv::asset_load_material(engine, "hello_cpp/ball.material.json", assets.get());
    const auto* material = kv::asset_material(engine, ball);
    if (material == nullptr) return false;

    auto blob = Blob{engine, kv::engine_ktable(engine, g_blob)->spawn(
        kv::transform2_at({}),
        kv::Sprite{.material = material->material, .size = {at_rest.size, at_rest.size}, .tint = at_rest.tint, .layer = 1})};
    if (!blob) return false;

    auto* const memory = kv::arena_push_n<Game>(self.arena, 1);
    if (memory == nullptr) return false;
    self.set_state(std::construct_at(memory, std::move(assets), std::move(blob)));
    say("the blob is up, in a field of {}x{}", window.width, window.height);
    return true;
}

// The arena frees the bytes; the Game in them has things to give back first.
auto shutdown(kv::Engine&, kv::ModuleInstance& self) -> void {
    if (auto* const game = self.state_as<Game>()) {
        std::destroy_at(game);
        say("the blob is down");
    }
}

} // namespace

// What the module record below names, from outside the unnamed namespace.
inline constexpr auto& events   = k_events;
inline constexpr auto& ktables  = k_ktables;
inline constexpr auto& systems  = k_systems;
inline constexpr auto& handlers = k_handlers;
inline constexpr auto* start    = startup;
inline constexpr auto* stop     = shutdown;
inline constexpr auto  extent   = window;

} // namespace hello_cpp

KV_MODULE_DEFINE(kv::hello_cpp_module) = {
    .name     = "hello_cpp",
    .events   = hello_cpp::events,
    .ktables  = hello_cpp::ktables,
    .systems  = hello_cpp::systems,
    .handlers = hello_cpp::handlers,
    .startup  = hello_cpp::start,
    .shutdown = hello_cpp::stop,
    .memory   = {.reserve = 64 * 1024}, // the Game
};

auto main(int argc, char** argv) -> int {
    return kv::frameloop_main(argc, argv, {.title = "hello, korvid (C++)", .width = hello_cpp::extent.width, .height = hello_cpp::extent.height});
}
