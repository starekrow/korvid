// Korvid platform_hid: whether the window is seen (WindowVisibility), the part every
// backend shares. A backend says which of its reasons to be hidden came or went; this
// keeps them and emits the event when the answer, or the reason given, changes.
#include "korvid/platform_hid/host_window.h"
#include "korvid/core/log.h"
#include "korvid/core/time.h"
#include "hid_backend.h"

namespace kv {

WindowHidden HostWindow::hidden_why() const {
    if (hidden_ & HiddenByProgram) return WindowHidden::Hidden;
    if (hidden_ & HiddenMinimized) return WindowHidden::Minimized;
    if (hidden_) return WindowHidden::Occluded;
    return WindowHidden::None;
}

void HostWindow::set_hidden(EventBus& bus, u8 reason, bool on) {
    hidden_ = on ? (u8)(hidden_ | reason) : (u8)(hidden_ & ~reason);
    // A backend whose pump waits while it is hidden (a phone's) sends before it waits, so
    // the state is right whenever anyone looks.
    if (on) send_visibility(bus);
}

void HostWindow::send_visibility(EventBus& bus) {
    WindowHidden why = hidden_why();
    if (why == hidden_sent_) return;
    hidden_sent_ = why;
    const char* what = why == WindowHidden::None ? "shown" : why == WindowHidden::Minimized ? "hidden: minimized"
                     : why == WindowHidden::Hidden ? "hidden by the program" : "hidden: covered or away";
    if (id_) KV_INFO("window", "window %u %s", id_, what);
    else KV_INFO("window", "%s", what);
    bus.emit(WindowVisibility{why == WindowHidden::None, why, id_});
}

// Maximized (KR63): what was asked, and when it is told as declined. Half a second is two
// configures on any compositor seen, and a frame's work on the others.
constexpr f64 kMaximizeWait = 0.5;

bool HostWindow::maximize(bool on) {
    if (!native_ || parent_ || !hid_window_maximize(*this, on)) return false;
    maximize_asked_ = on ? 1 : 2;
    maximize_by_    = time_now() + kMaximizeWait;
    return true;
}

void HostWindow::send_maximized(EventBus& bus) {
    bool answered = maximize_asked_ && maximized_ == (maximize_asked_ == 1);
    bool declined = maximize_asked_ && !answered && time_now() >= maximize_by_;
    if (answered || declined) maximize_asked_ = 0;
    if (maximized_ == maximized_sent_ && !declined) return;
    maximized_sent_ = maximized_;
    KV_INFO("window", "window %u %s%s at %ux%u", id_, maximized_ ? "maximized" : "not maximized", declined ? " (the request was not carried out)" : "", width_, height_);
    bus.emit(WindowMaximized{maximized_, width_, height_, id_});
}

} // namespace kv
