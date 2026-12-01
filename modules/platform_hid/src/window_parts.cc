// Korvid platform_hid: a window's shape, grips and bounds, the part every backend shares.
// HostWindow keeps what the program gave; the backend applies what the window holds now
// (hid_window_shape, _grips, _bounds), at the call and again whenever its size or scale
// makes the kept copy mean something new.
#include "korvid/platform_hid/host_window.h"
#include "korvid/core/log.h"
#include "korvid/core/time.h"
#include "hid_backend.h"
#include <string.h>

namespace kv {

// How long set_scale's loosened bounds wait for a new size, as maximize() waits.
constexpr f64 kBoundsWait = 0.5;

bool HostWindow::shape(const u8* alpha, u32 w, u32 h) {
    if (!native_) return false;
    shape_.clear();
    shape_w_ = shape_h_ = 0;
    if (alpha && w && h) {
        memcpy(shape_.push_n(w * h), alpha, (usize)w * h);
        shape_w_ = w;
        shape_h_ = h;
    }
    return hid_window_shape(*this);
}

bool HostWindow::grips(const WindowGripRect* list, u32 count) {
    if (!native_) return false;
    if (count > KV_WINDOW_GRIPS) {
        static bool told = false;
        if (!told) KV_WARN("window", "%u grips given, %u kept: the rest are not the OS's", count, KV_WINDOW_GRIPS);
        told = true;
        count = KV_WINDOW_GRIPS;
    }
    if (count) memcpy(grips_, list, (usize)count * sizeof *list);
    grip_count_ = count;
    return hid_window_grips(*this);
}

WindowGrip HostWindow::grip_at(f32 x, f32 y) const {
    for (u32 i = grip_count_; i-- > 0;) {
        const rect2& r = grips_[i].rect;
        if (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h) return grips_[i].grip;
    }
    return WindowGrip::None;
}

void HostWindow::bounds(u32 min_w, u32 min_h, u32 max_w, u32 max_h) {
    const u32 given[4] = {min_w, min_h, max_w, max_h};
    memcpy(bounds_given_, given, sizeof given);
    bounds_given_scale_ = scale_;
    if (bounds_settle_by_ > 0.0) return; // a change of scale under way: exact at its end
    memcpy(bounds_, given, sizeof given);
    if (native_) hid_window_bounds(*this);
}

void hid_bounds_at(const u32 given[4], u32 from, u32 to, u32 out[4]) {
    for (u32 i = 0; i < 4; ++i) {
        u64 v = from ? ((u64)given[i] * to + from / 2) / from : given[i];
        out[i] = given[i] && !v ? 1 : (u32)v;
    }
}

// The lesser least and the greater most, none where either has none. A compositor brought
// back the size from before a shrink when a bound came just after it (GNOME's, KR71), so the
// exact ones wait for the new size, and are not sent where these are already they.
void hid_bounds_loosen(HostWindow& w, u32 from) {
    const u32* g = w.bounds_given_;
    if (!(g[0] | g[1] | g[2] | g[3])) return;
    u32 a[4], b[4], both[4];
    hid_bounds_at(g, w.bounds_given_scale_, from, a);
    hid_bounds_at(g, w.bounds_given_scale_, w.scale_, b);
    if (w.bounds_settle_by_ > 0.0) memcpy(a, w.bounds_, sizeof a); // still loosened for the last one
    for (u32 i = 0; i < 2; ++i) both[i] = a[i] < b[i] ? a[i] : b[i];
    for (u32 i = 2; i < 4; ++i) both[i] = !a[i] || !b[i] ? 0 : a[i] > b[i] ? a[i] : b[i];
    memcpy(w.bounds_, both, sizeof both);
    w.bounds_settle_by_ = memcmp(both, b, sizeof both) ? time_now() + kBoundsWait : 0.0;
    w.bounds_settle_w_ = w.width_;
    w.bounds_settle_h_ = w.height_;
    hid_window_bounds(w);
}

void hid_bounds_settle(HostWindow& w) {
    if (w.bounds_settle_by_ <= 0.0) return;
    if (w.width_ == w.bounds_settle_w_ && w.height_ == w.bounds_settle_h_ && time_now() < w.bounds_settle_by_) return;
    w.bounds_settle_by_ = 0.0;
    hid_bounds_at(w.bounds_given_, w.bounds_given_scale_, w.scale_, w.bounds_);
    hid_window_bounds(w);
}

bool HostWindow::keep_above(bool on) {
    if (!native_ || parent_ || !hid_window_above(*this, on)) return false;
    above_ = on;
    return true;
}

bool HostWindow::raise() {
    if (!native_ || parent_ || (hidden_ & (HiddenByProgram | HiddenMinimized))) return false;
    return hid_window_raise(*this);
}

namespace {
HostWindow* g_windows = nullptr; // the module's list (hid_windows_set)
}

void hid_windows_set(HostWindow* list) { g_windows = list; }
HostWindow* hid_window(u32 id) { return g_windows && id < KV_WINDOWS ? &g_windows[id] : nullptr; }

void hid_window_parts_reset(HostWindow& w) {
    w.shape_.free();
    w.shape_w_ = w.shape_h_ = 0;
    w.grip_count_ = 0;
    for (u32& b : w.bounds_) b = 0;
    for (u32& b : w.bounds_given_) b = 0;
    w.bounds_given_scale_ = 1;
    w.bounds_settle_by_ = 0.0;
    w.bounds_scale_ = 0.0f;
    w.transparent_ = false;
    w.above_ = false;
}

} // namespace kv
