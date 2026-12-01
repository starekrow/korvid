#include "korvid/platform_hid/host_window.h"
#include "korvid/platform_hid/events.h"
#include "korvid/core/log.h"
#include "korvid/core/atomic.h"
#include "korvid/core/utf8.h"
#include <string.h>
#include "../hid_backend.h"
#include "../sdl3_pads/sdl_pads.h"
#include <SDL3/SDL.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
// macOS's live resize (below): AppKit's, so not on iOS, where a window is the screen.
#if defined(__APPLE__) && TARGET_OS_OSX
#define KV_LIVE_RESIZE_TIMER 1
#include <CoreFoundation/CoreFoundation.h>
#else
#define KV_LIVE_RESIZE_TIMER 0
#endif

namespace kv {

#if KV_LIVE_RESIZE_TIMER
// A live resize runs AppKit's event-tracking loop on the main thread, inside SDL_PollEvent,
// until the mouse is released: pump does not return, and no frame runs. SDL sends live-resize
// expose events from inside it, but only while the size changes, not while the mouse holds
// still. A run-loop timer in the event-tracking mode alone fires only there, steadily, and
// never during an ordinary pump (the default mode): the window's on_modal hook runs from it.
// The mode's name is AppKit's NSEventTrackingRunLoopMode, as a CFString.
namespace {
constexpr CFTimeInterval kModalInterval = 0.004;

void modal_tick(CFRunLoopTimerRef, void* info) {
    HostWindow* w = (HostWindow*)info;
    if (w->modal_fn_) w->modal_fn_(w->modal_ctx_);
}

void* modal_timer_start(HostWindow* w) {
    CFRunLoopTimerContext ctx = {0, w, nullptr, nullptr, nullptr};
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + kModalInterval,
                                               kModalInterval, 0, 0, modal_tick, &ctx);
    if (t) CFRunLoopAddTimer(CFRunLoopGetMain(), t, CFSTR("NSEventTrackingRunLoopMode"));
    return t;
}

void modal_timer_stop(void* timer) {
    if (!timer) return;
    CFRunLoopTimerInvalidate((CFRunLoopTimerRef)timer);
    CFRelease((CFRunLoopTimerRef)timer);
}
} // namespace
#endif

// platform_wake's event (KR26): pushed to end SDL_WaitEventTimeout, and taken by the pump.
u32 g_wake_event = 0;

bool hid_video_up() {
    if (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) return true;
    // SDL keeps the display on for as long as its video is up, a game paused in the
    // background included. The engine does not (engine slice 14, KR47): the frame loop holds
    // the display while a game is being played (platform_keep_awake), and nothing else does.
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    // A click on a window of the program's that is not focused is that window's, focus and
    // all, as Win32 gives it (engine slice 17, KR66). SDL's default drops it: on Wayland a
    // press within 10 ms of the focus coming is ignored, and the compositor focuses a window
    // on the click itself, so under GNOME the first click on a second window did nothing. On
    // macOS it is the window's acceptsFirstMouse.
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        KV_ERROR("hid", "SDL video unavailable: %s", SDL_GetError());
        return false;
    }
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) KV_WARN("input", "SDL gamepads unavailable: %s", SDL_GetError());
    KV_INFO("hid", "video driver '%s'", SDL_GetCurrentVideoDriver());
    return true;
}

void hid_video_down() {
    if (SDL_WasInit(SDL_INIT_GAMEPAD) & SDL_INIT_GAMEPAD) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    if (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

bool hid_backend_startup() {
    SDL_SetHint(SDL_HINT_APP_NAME, "korvid");
    // Headless until a window opens: video and gamepads come up with the first window
    // (HostWindow::open), so tests run where there is no display.
    if (!SDL_InitSubSystem(SDL_INIT_EVENTS)) {
        KV_ERROR("hid", "SDL events unavailable: %s", SDL_GetError());
        return false;
    }
    g_wake_event = SDL_RegisterEvents(1);
    if (!g_wake_event) KV_WARN("hid", "no SDL event for a wake: a wait ends only by the window or the time");
    int ver = SDL_GetVersion();
    KV_INFO("hid", "SDL %d.%d.%d, headless until a window opens",
            SDL_VERSIONNUM_MAJOR(ver), SDL_VERSIONNUM_MINOR(ver), SDL_VERSIONNUM_MICRO(ver));
    return true;
}

void hid_backend_shutdown() {
    hid_video_down();
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    if (SDL_WasInit(0) == 0) SDL_Quit(); // the last SDL user out (platform_audio may still hold audio)
}

namespace {

// Whether what a transparent window draws clear shows what is behind it. Wayland and macOS
// composite every window. X11 composites when a compositing manager holds the screen's
// _NET_WM_CM_Sn selection; without one an ARGB window shows its clear parts black. Xlib is
// SDL's, opened by name as SDL opens it, so the engine links no X library of its own.
bool sdl_composited(SDL_Window* w, bool x11_alpha) {
    if (!(SDL_GetWindowFlags(w) & SDL_WINDOW_TRANSPARENT)) return false;
    if (strcmp(SDL_GetCurrentVideoDriver(), "x11") != 0) return true;
#if defined(__APPLE__)
    (void)x11_alpha;
    return true;
#else
    SDL_PropertiesID props = SDL_GetWindowProperties(w);
    void* dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    i64 screen = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_SCREEN_NUMBER, 0);
    static SDL_SharedObject* x11 = SDL_LoadObject("libX11.so.6");
    if (!dpy || !x11) return true; // cannot ask: take SDL's word, an ARGB visual
    using InternAtom = unsigned long (*)(void*, const char*, int);
    using SelectionOwner = unsigned long (*)(void*, unsigned long);
    auto intern = (InternAtom)SDL_LoadFunction(x11, "XInternAtom");
    auto owner  = (SelectionOwner)SDL_LoadFunction(x11, "XGetSelectionOwner");
    if (!intern || !owner) return true;
    char name[32];
    SDL_snprintf(name, sizeof name, "_NET_WM_CM_S%d", (int)screen);
    // And the window has an alpha visual: SDL gives one to a window it draws (its software
    // surface, GL), not to a Vulkan window, unless asked (x11_alpha_visual), and does not
    // say which it gave.
    return x11_alpha && owner(dpy, intern(dpy, name, 0)) != 0;
#endif
}

// Whether X11's window manager says it keeps windows above others: _NET_WM_STATE_ABOVE in
// the root's _NET_SUPPORTED, and one running (_NET_SUPPORTING_WM_CHECK names its window).
// SDL sets the state whether or not any manager reads it.
bool sdl_x11_may_keep_above(SDL_Window* w) {
#if defined(__APPLE__)
    (void)w;
    return true;
#else
    SDL_PropertiesID props = SDL_GetWindowProperties(w);
    void* dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    int screen = (int)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_SCREEN_NUMBER, 0);
    static SDL_SharedObject* x11 = SDL_LoadObject("libX11.so.6");
    if (!dpy || !x11) return false;
    using InternAtom = unsigned long (*)(void*, const char*, int);
    using Root = unsigned long (*)(void*, int);
    using GetProperty = int (*)(void*, unsigned long, unsigned long, long, long, int, unsigned long, unsigned long*, int*, unsigned long*, unsigned long*, unsigned char**);
    using Free = int (*)(void*);
    auto intern = (InternAtom)SDL_LoadFunction(x11, "XInternAtom");
    auto root   = (Root)SDL_LoadFunction(x11, "XRootWindow");
    auto get    = (GetProperty)SDL_LoadFunction(x11, "XGetWindowProperty");
    auto freed  = (Free)SDL_LoadFunction(x11, "XFree");
    if (!intern || !root || !get || !freed) return false;
    constexpr unsigned long kAtom = 4, kWindow = 33; // Xatom.h's XA_ATOM, XA_WINDOW
    auto holds = [&](const char* prop, unsigned long type, unsigned long want) {
        unsigned long got = 0, n = 0, after = 0;
        int fmt = 0;
        unsigned char* data = nullptr;
        bool yes = false;
        if (get(dpy, root(dpy, screen), intern(dpy, prop, 0), 0, 4096, 0, type, &got, &fmt, &n, &after, &data) == 0 && data && fmt == 32)
            for (unsigned long i = 0; i < n && !yes; ++i) yes = !want || ((unsigned long*)data)[i] == want;
        if (data) freed(data);
        return yes;
    };
    return holds("_NET_SUPPORTING_WM_CHECK", kWindow, 0) && holds("_NET_SUPPORTED", kAtom, intern(dpy, "_NET_WM_STATE_ABOVE", 0));
#endif
}

// A 32-bit TrueColor visual's id on X11, for SDL_HINT_VIDEO_X11_WINDOW_VISUALID, so a
// transparent Vulkan window has alpha to present: from a connection of its own, since
// SDL's display is not to be had before a window. 0 where there is none or no Xlib.
unsigned long x11_alpha_visual() {
#if defined(__APPLE__)
    return 0;
#else
    static SDL_SharedObject* x11 = SDL_LoadObject("libX11.so.6");
    if (!x11) return 0;
    struct VisualInfo { void* visual; unsigned long visualid; int screen, depth, c_class; unsigned long masks[3]; int colormap_size, bits_per_rgb; };
    using Open = void* (*)(const char*);
    using Close = int (*)(void*);
    using Screen = int (*)(void*);
    using Match = int (*)(void*, int, int, int, VisualInfo*);
    auto open_d  = (Open)SDL_LoadFunction(x11, "XOpenDisplay");
    auto close_d = (Close)SDL_LoadFunction(x11, "XCloseDisplay");
    auto screen  = (Screen)SDL_LoadFunction(x11, "XDefaultScreen");
    auto match   = (Match)SDL_LoadFunction(x11, "XMatchVisualInfo");
    if (!open_d || !close_d || !screen || !match) return 0;
    void* dpy = open_d(nullptr);
    if (!dpy) return 0;
    VisualInfo vi{};
    constexpr int kTrueColor = 4; // X.h's
    unsigned long id = match(dpy, screen(dpy), 32, kTrueColor, &vi) ? vi.visualid : 0;
    close_d(dpy);
    return id;
#endif
}

// X11 with no compositor: SDL gives a transparent window's shape as its input shape alone,
// and the clear parts show black. The same shape as the window's bounding shape cuts them
// out, one bit a pixel (`shape` null: the whole rect again). Through SDL's Xlib and Xext,
// opened by name. Nothing on another driver, or with a compositor.
void sdl_x11_bounding(SDL_Window* w, const SDL_Surface* shape) {
#if defined(__APPLE__)
    (void)w; (void)shape;
#else
    if (strcmp(SDL_GetCurrentVideoDriver(), "x11") != 0) return;
    SDL_PropertiesID props = SDL_GetWindowProperties(w);
    void* dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    unsigned long win = (unsigned long)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    static SDL_SharedObject* x11 = SDL_LoadObject("libX11.so.6");
    static SDL_SharedObject* xext = SDL_LoadObject("libXext.so.6");
    if (!dpy || !win || !x11 || !xext) {
        static bool told = false;
        if (!told) KV_INFO("window", "no Xext to cut the window's shape out: its clear parts show black");
        told = true;
        return;
    }
    using CreateBitmap = unsigned long (*)(void*, unsigned long, const char*, unsigned, unsigned);
    using FreePixmap = int (*)(void*, unsigned long);
    using CombineMask = void (*)(void*, unsigned long, int, int, int, unsigned long, int);
    auto create  = (CreateBitmap)SDL_LoadFunction(x11, "XCreateBitmapFromData");
    auto release = (FreePixmap)SDL_LoadFunction(x11, "XFreePixmap");
    auto combine = (CombineMask)SDL_LoadFunction(xext, "XShapeCombineMask");
    if (!create || !release || !combine) return;
    constexpr int kShapeBounding = 0, kShapeInput = 2, kShapeSet = 0; // X11/extensions/shape.h's
    // Cleared: both shapes back to the whole window, the input one too, which SDL's own
    // X11 shape set (KR62: SDL is never handed a null shape to clear it).
    if (!shape) { combine(dpy, win, kShapeBounding, 0, 0, 0, kShapeSet); combine(dpy, win, kShapeInput, 0, 0, 0, kShapeSet); return; }
    // A bitmap's rows are whole bytes, least significant bit first.
    u32 stride = ((u32)shape->w + 7) / 8;
    Array<u8> bits;
    u8* b = bits.push_n(stride * (u32)shape->h);
    memset(b, 0, (usize)stride * (u32)shape->h);
    for (int y = 0; y < shape->h; ++y) {
        const u32* row = (const u32*)((const u8*)shape->pixels + (usize)y * (usize)shape->pitch);
        for (int x = 0; x < shape->w; ++x)
            if (row[x] >> 24) b[(usize)y * stride + (u32)x / 8] |= (u8)(1u << (x & 7));
    }
    unsigned long pm = create(dpy, win, (const char*)b, (unsigned)shape->w, (unsigned)shape->h);
    bits.free();
    if (!pm) return;
    combine(dpy, win, kShapeBounding, 0, 0, pm, kShapeSet);
    release(dpy, pm);
#endif
}

// Wayland: SDL keeps a window's shape for its own renderer's alpha and gives the compositor
// no input region, so a click on a clear part still lands on the window. The engine sets
// the surface's input region itself, from the shape's runs (window units, as the surface's
// coordinates are), through SDL's libwayland-client opened by name, and the next present
// commits it. A compositor of its own is bound once on SDL's display, on a queue of its
// own, so nothing of SDL's is dispatched here. `shape` null: input everywhere again.
// The protocol's numbers are wayland.xml's; the calls are libwayland-client's ABI, written
// out so no Wayland header is needed.
struct WlLib {
    void* (*marshal)(void*, u32, const void*, u32, u32, ...) = nullptr; // wl_proxy_marshal_flags
    u32   (*version)(void*) = nullptr;                                   // wl_proxy_get_version
    void* (*wrapper)(void*) = nullptr;                                   // wl_proxy_create_wrapper
    void  (*wrapper_destroy)(void*) = nullptr;
    void  (*set_queue)(void*, void*) = nullptr;
    int   (*add_listener)(void*, void (**)(void), void*) = nullptr;
    void* (*create_queue)(void*) = nullptr;                              // wl_display_create_queue
    int   (*roundtrip_queue)(void*, void*) = nullptr;
    const void* registry_iface = nullptr;   // wl_registry_interface
    const void* compositor_iface = nullptr; // wl_compositor_interface
    const void* region_iface = nullptr;     // wl_region_interface
    void* queue = nullptr;
    void* compositor = nullptr;
    bool  tried = false;
};
WlLib g_wl;

void wl_global(void* data, void* registry, u32 name, const char* iface, u32 version) {
    WlLib& l = *(WlLib*)data;
    if (l.compositor || strcmp(iface, "wl_compositor") != 0) return;
    u32 v = version < 4 ? version : 4;
    // wl_registry.bind (opcode 0), new_id untyped: name, the interface's name, version, the id.
    l.compositor = l.marshal(registry, 0, l.compositor_iface, v, 0, name, "wl_compositor", v, nullptr);
}
void wl_global_remove(void*, void*, u32) {}

void* wl_compositor_for(void* display) {
    WlLib& l = g_wl;
    if (l.tried) return l.compositor;
    l.tried = true;
    SDL_SharedObject* so = SDL_LoadObject("libwayland-client.so.0");
    if (!so) return nullptr;
    l.marshal         = (decltype(l.marshal))SDL_LoadFunction(so, "wl_proxy_marshal_flags");
    l.version         = (decltype(l.version))SDL_LoadFunction(so, "wl_proxy_get_version");
    l.wrapper         = (decltype(l.wrapper))SDL_LoadFunction(so, "wl_proxy_create_wrapper");
    l.wrapper_destroy = (decltype(l.wrapper_destroy))SDL_LoadFunction(so, "wl_proxy_wrapper_destroy");
    l.set_queue       = (decltype(l.set_queue))SDL_LoadFunction(so, "wl_proxy_set_queue");
    l.add_listener    = (decltype(l.add_listener))SDL_LoadFunction(so, "wl_proxy_add_listener");
    l.create_queue    = (decltype(l.create_queue))SDL_LoadFunction(so, "wl_display_create_queue");
    l.roundtrip_queue = (decltype(l.roundtrip_queue))SDL_LoadFunction(so, "wl_display_roundtrip_queue");
    l.registry_iface  = (const void*)SDL_LoadFunction(so, "wl_registry_interface");
    l.compositor_iface = (const void*)SDL_LoadFunction(so, "wl_compositor_interface");
    l.region_iface    = (const void*)SDL_LoadFunction(so, "wl_region_interface");
    if (!l.marshal || !l.version || !l.wrapper || !l.wrapper_destroy || !l.set_queue || !l.add_listener || !l.create_queue ||
        !l.roundtrip_queue || !l.registry_iface || !l.compositor_iface || !l.region_iface) return nullptr;
    l.queue = l.create_queue(display);
    void* d = l.wrapper(display);
    if (!l.queue || !d) return nullptr;
    l.set_queue(d, l.queue);
    void* registry = l.marshal(d, 1, l.registry_iface, l.version(d), 0, nullptr); // wl_display.get_registry
    l.wrapper_destroy(d);
    if (!registry) return nullptr;
    static void (*listener[2])(void) = {(void (*)(void))wl_global, (void (*)(void))wl_global_remove};
    l.add_listener(registry, listener, &l);
    l.roundtrip_queue(display, l.queue);
    // The registry stays: destroying it is a request a compositor of this age may refuse.
    return l.compositor;
}

void sdl_wayland_input(SDL_Window* w, const SDL_Surface* shape) {
    if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") != 0) return;
    SDL_PropertiesID props = SDL_GetWindowProperties(w);
    void* display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
    void* surface = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    void* compositor = display && surface ? wl_compositor_for(display) : nullptr;
    if (!compositor) {
        static bool told = false;
        if (!told) KV_WARN("window", "no Wayland compositor to give an input region to: clicks on the clear parts reach the window");
        told = true;
        return;
    }
    WlLib& l = g_wl;
    constexpr u32 kSetInputRegion = 5, kCreateRegion = 1, kRegionAdd = 1, kRegionDestroy = 0, kMarshalDestroy = 1;
    if (!shape) { l.marshal(surface, kSetInputRegion, nullptr, l.version(surface), 0, nullptr); return; }
    void* region = l.marshal(compositor, kCreateRegion, l.region_iface, l.version(compositor), 0, nullptr);
    if (!region) return;
    // Each row's runs of input, and a run as tall as the rows below it that have the same
    // runs: a disc is a few hundred rects.
    auto in = [&](int x, int y) { return (((const u32*)((const u8*)shape->pixels + (usize)y * (usize)shape->pitch))[x] >> 24) != 0; };
    auto same_row = [&](int a, int b) {
        for (int x = 0; x < shape->w; ++x) if (in(x, a) != in(x, b)) return false;
        return true;
    };
    for (int y = 0; y < shape->h;) {
        int y1 = y + 1;
        while (y1 < shape->h && same_row(y, y1)) ++y1;
        for (int x = 0; x < shape->w;) {
            if (!in(x, y)) { ++x; continue; }
            int x1 = x + 1;
            while (x1 < shape->w && in(x1, y)) ++x1;
            l.marshal(region, kRegionAdd, nullptr, l.version(region), 0, x, y, x1 - x, y1 - y);
            x = x1;
        }
        y = y1;
    }
    l.marshal(surface, kSetInputRegion, nullptr, l.version(surface), 0, region);
    l.marshal(region, kRegionDestroy, nullptr, l.version(region), kMarshalDestroy);
}

// SDL's hit test asks in window units; the grips are framebuffer pixels. Nothing is a grip
// while a button is held (engine slice 17, KR66): SDL 3.4's Wayland backend tests again at
// the release, from where the last motion was, so a press on a button dragged onto a title
// bar was let go as the start of a move. SDL swallowed the release, the compositor began a
// move that waited for one, and the pointer stayed confined until the next click. A press
// on a grip is still one: SDL tests it from the motion before, with no button held.
SDL_HitTestResult sdl_hit_test(SDL_Window*, const SDL_Point* p, void* data) {
    const HostWindow& w = *(const HostWindow*)data;
    if (SDL_GetMouseState(nullptr, nullptr) != 0) return SDL_HITTEST_NORMAL;
    f32 k = w.backend_scale();
    switch (w.grip_at((f32)p->x * k, (f32)p->y * k)) {
    case WindowGrip::Move: return SDL_HITTEST_DRAGGABLE;
    case WindowGrip::N:    return SDL_HITTEST_RESIZE_TOP;
    case WindowGrip::NE:   return SDL_HITTEST_RESIZE_TOPRIGHT;
    case WindowGrip::E:    return SDL_HITTEST_RESIZE_RIGHT;
    case WindowGrip::SE:   return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    case WindowGrip::S:    return SDL_HITTEST_RESIZE_BOTTOM;
    case WindowGrip::SW:   return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    case WindowGrip::W:    return SDL_HITTEST_RESIZE_LEFT;
    case WindowGrip::NW:   return SDL_HITTEST_RESIZE_TOPLEFT;
    case WindowGrip::None: break;
    }
    return SDL_HITTEST_NORMAL;
}

} // namespace

// The mask scaled to the window's size in window units (what SDL's shape is in), nearest
// neighbour, and cut at a half: SDL's backends each read its alpha with their own threshold
// (X11's shape is one bit), so it gets 0 or 255 and nothing between.
bool hid_window_shape(HostWindow& hw) {
    SDL_Window* w = (SDL_Window*)hw.native_;
    if (!w) return false;
    if (!(SDL_GetWindowFlags(w) & SDL_WINDOW_TRANSPARENT)) {
        static bool told = false;
        if (!told) KV_WARN("window", "a shape on a window not opened transparent (WindowDesc::transparent): it stays a rectangle");
        told = true;
        return false;
    }
    if (!hw.shape_.len) {
        // Not SDL_SetWindowShape(w, NULL): SDL 3.4 hands the null to SDL_ConvertSurface, which
        // reads it, and faults (KR62). SDL keeps the shape as the window's property, which its
        // backends read (Cocoa at each mouse move, the resize path to apply it again):
        // clearing that frees SDL's copy, and what was set from it is reset here.
        SDL_ClearProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_SHAPE_POINTER);
        sdl_x11_bounding(w, nullptr);
        sdl_wayland_input(w, nullptr);
        return true;
    }
    int ww = 0, wh = 0;
    if (!SDL_GetWindowSize(w, &ww, &wh) || ww <= 0 || wh <= 0) return false;
    SDL_Surface* s = SDL_CreateSurface(ww, wh, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return false;
    for (int y = 0; y < wh; ++y) {
        u32* row = (u32*)((u8*)s->pixels + (usize)y * (usize)s->pitch);
        const u8* src = hw.shape_.data + (usize)((u64)y * hw.shape_h_ / (u32)wh) * hw.shape_w_;
        for (int x = 0; x < ww; ++x) row[x] = src[(u64)x * hw.shape_w_ / (u32)ww] >= 128 ? 0xFFFFFFFFu : 0x00FFFFFFu;
    }
    bool ok = SDL_SetWindowShape(w, s);
    if (ok && !hw.transparent_) sdl_x11_bounding(w, s);
    if (ok) sdl_wayland_input(w, s);
    SDL_DestroySurface(s);
    if (!ok) {
        static bool told = false;
        if (!told) KV_WARN("window", "SDL_SetWindowShape: %s", SDL_GetError());
        told = true;
    }
    return ok;
}

bool hid_window_grips(HostWindow& hw) {
    SDL_Window* w = (SDL_Window*)hw.native_;
    if (!w) return false;
    if (!SDL_SetWindowHitTest(w, hw.grip_count_ ? sdl_hit_test : nullptr, &hw)) {
        static bool told = false;
        if (!told) KV_WARN("window", "SDL_SetWindowHitTest: %s", SDL_GetError());
        told = true;
        return false;
    }
    return true;
}

// SDL's sizes are window units: a minimum rounds up, a maximum down.
void hid_window_bounds(HostWindow& hw) {
    SDL_Window* w = (SDL_Window*)hw.native_;
    if (!w) return;
    f32 k = hw.backend_scale();
    hw.bounds_scale_ = k;
    auto up   = [&](u32 px) { return px ? (int)((f32)px / k + 0.999f) : 0; };
    auto down = [&](u32 px) { return px ? (int)((f32)px / k) : 0; };
    int lo[2] = {up(hw.bounds_[0]), up(hw.bounds_[1])}, hi[2] = {down(hw.bounds_[2]), down(hw.bounds_[3])};
    // Only what changed: a compositor answers a bound it has already with a configure.
    int was_lo[2] = {}, was_hi[2] = {};
    SDL_GetWindowMinimumSize(w, &was_lo[0], &was_lo[1]);
    SDL_GetWindowMaximumSize(w, &was_hi[0], &was_hi[1]);
    bool send_hi = hi[0] != was_hi[0] || hi[1] != was_hi[1];
    // SDL refuses a least over the most it has: then the most goes first.
    bool hi_first = (was_hi[0] && lo[0] > was_hi[0]) || (was_hi[1] && lo[1] > was_hi[1]);
    if (send_hi && hi_first) SDL_SetWindowMaximumSize(w, hi[0], hi[1]);
    if (lo[0] != was_lo[0] || lo[1] != was_lo[1]) SDL_SetWindowMinimumSize(w, lo[0], lo[1]);
    if (send_hi && !hi_first) SDL_SetWindowMaximumSize(w, hi[0], hi[1]);
}

namespace {

// X11 with XInput2 (KR74): SDL takes no grab at a press, relying on the one the server gives
// a button that is down, and lets go of that one itself as a window gains the focus, which a
// press on a window without it does. Then the drag is cut where the pointer leaves. So the
// engine grabs the pointer itself, an XInput2 grab, whose events SDL goes on reading (under a
// core grab the server sends core ones, which it does not), and again when it may have lost
// it. Not with XInput2 off in SDL, which then grabs for itself; nor below SDL 3.4, which was
// not looked at. Through SDL's Xlib and libXi, opened by name; the numbers are XI2.h's.
struct XiMask { int deviceid; int mask_len; unsigned char* mask; };
struct XiLib {
    bool  tried = false;
    int   (*client_pointer)(void*, unsigned long, int*) = nullptr;
    int   (*grab)(void*, int, unsigned long, unsigned long, unsigned long, int, int, int, XiMask*) = nullptr;
    int   (*ungrab)(void*, int, unsigned long) = nullptr;
    int   (*flush)(void*) = nullptr;
    int   (*query)(void*, unsigned long, unsigned long*, unsigned long*, int*, int*, int*, int*, unsigned*) = nullptr;
};
XiLib       g_xi;
HostWindow* g_x11_grab = nullptr; // the window that holds the grab, while it is wanted
bool        g_x11_regrab = false; // an event heard since that may have cost it

bool xi_up() {
    if (g_xi.tried) return g_xi.grab != nullptr;
    g_xi.tried = true;
#if !defined(__APPLE__)
    if (SDL_GetVersion() < SDL_VERSIONNUM(3, 4, 0) || !SDL_GetHintBoolean("SDL_VIDEO_X11_XINPUT2", true)) return false;
    SDL_SharedObject* x11 = SDL_LoadObject("libX11.so.6");
    SDL_SharedObject* xi  = SDL_LoadObject("libXi.so.6");
    if (!x11 || !xi) return false;
    g_xi.client_pointer = (decltype(g_xi.client_pointer))SDL_LoadFunction(xi, "XIGetClientPointer");
    g_xi.ungrab         = (decltype(g_xi.ungrab))SDL_LoadFunction(xi, "XIUngrabDevice");
    g_xi.flush          = (decltype(g_xi.flush))SDL_LoadFunction(x11, "XFlush");
    g_xi.query          = (decltype(g_xi.query))SDL_LoadFunction(x11, "XQueryPointer");
    auto grab           = (decltype(g_xi.grab))SDL_LoadFunction(xi, "XIGrabDevice");
    if (g_xi.client_pointer && g_xi.ungrab && g_xi.flush && g_xi.query) g_xi.grab = grab;
#endif
    return g_xi.grab != nullptr;
}

void* x11_of(HostWindow& hw, unsigned long* win) {
    SDL_PropertiesID props = SDL_GetWindowProperties((SDL_Window*)hw.native_);
    *win = (unsigned long)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
}

void x11_ungrab() {
    HostWindow* hw = g_x11_grab;
    g_x11_grab = nullptr;
    g_x11_regrab = false;
    unsigned long win = 0;
    void* dpy = hw && hw->native_ ? x11_of(*hw, &win) : nullptr;
    int dev = 0;
    if (!dpy || !g_xi.client_pointer(dpy, 0, &dev)) return;
    g_xi.ungrab(dpy, dev, 0);
    g_xi.flush(dpy);
}

// Grabs, or grabs again. With no button down any more there is nothing to hold, and a grab
// would keep the desktop's pointer.
bool x11_grab(HostWindow& hw) {
    unsigned long win = 0, root = 0, child = 0;
    void* dpy = x11_of(hw, &win);
    int dev = 0, rx, ry, wx, wy;
    unsigned state = 0;
    if (!dpy || !win || !g_xi.client_pointer(dpy, 0, &dev)) return false;
    g_x11_grab = &hw;
    g_x11_regrab = false;
    constexpr unsigned kButtons = 0x1f00; // X.h's Button1Mask to Button5Mask
    if (!g_xi.query(dpy, win, &root, &child, &rx, &ry, &wx, &wy, &state) || !(state & kButtons)) { x11_ungrab(); return false; }
    unsigned char bits[4] = {};
    bits[0] = 1 << 4 | 1 << 5 | 1 << 6; // XI_ButtonPress, XI_ButtonRelease, XI_Motion
    XiMask m{dev, sizeof bits, bits};
    int got = g_xi.grab(dpy, dev, win, 0, 0, 1, 1, 0, &m); // both modes XIGrabModeAsync; owner_events off: all of it the window's
    if (got != 0) { x11_ungrab(); return false; } // another program's, or the window is not seen
    return true;
}

// After a pump's events: the grab is taken again if it may be gone, and let go once nothing
// is held, whether or not anyone said so.
void x11_grab_keep(const Input& input) {
    if (!g_x11_grab) return;
    if (!g_x11_grab->native_ || !input.raw.mouse.buttons) x11_ungrab();
    else if (g_x11_regrab) x11_grab(*g_x11_grab);
}

} // namespace

bool HostWindow::open(const WindowDesc& desc) {
    KV_ASSERT(!native_);
    if (!hid_video_up()) return false; // the module starts headless
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
    if (desc.surface == WindowSurface::Vulkan) flags |= SDL_WINDOW_VULKAN; // also loads the Vulkan loader
    if (desc.surface == WindowSurface::Metal) flags |= SDL_WINDOW_METAL;   // SDL_Metal_CreateView needs it
    if (desc.borderless) flags |= SDL_WINDOW_BORDERLESS;
    if (desc.transparent) flags |= SDL_WINDOW_TRANSPARENT | SDL_WINDOW_BORDERLESS;
    // A place to open at: made hidden, placed, then shown, so the place is given in this
    // window's own scale and before the desktop maps it where it would.
    bool place = desc.placed && hid_backend_can_place();
    if (place || desc.hidden) flags |= SDL_WINDOW_HIDDEN;
    // The display's own pixels, everywhere SDL is the backend (Apple's Retina, a Wayland
    // output at a scale): without this the backing store is in window units and the
    // compositor scales it up, blurred, so a 2x display shows a quarter of the pixels. With it
    // the framebuffer is in pixels, which is what width() and height() promise, and pointers
    // scale by backend_scale() (engine slice 16, Decided 5: text stays crisp; on Linux this
    // was Apple's alone before). Not for a software window off Apple: the CPU renderer draws
    // at half the pixels at 2 and above by itself, and SDL presents a software frame on
    // Wayland as a texture through EGL, so a buffer at the display's pixels was four times the
    // upload for nothing seen (arcfire on the CPU renderer at 2x: 53 ms a present).
#if !defined(__APPLE__)
    if (desc.surface != WindowSurface::Software)
#endif
        flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    bool x11_visual = false;
    if (desc.transparent && strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0) {
        if (unsigned long id = x11_alpha_visual()) {
            char hex[24];
            SDL_snprintf(hex, sizeof hex, "0x%lx", id);
            x11_visual = SDL_SetHint(SDL_HINT_VIDEO_X11_WINDOW_VISUALID, hex);
        }
    }
    SDL_Window* w = nullptr;
    if (desc.parent) { // a popup menu: xdg_popup on Wayland, override-redirect on X11, a child window on macOS
        SDL_WindowFlags pf = SDL_WINDOW_POPUP_MENU | (flags & (SDL_WINDOW_VULKAN | SDL_WINDOW_METAL | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIGH_PIXEL_DENSITY));
        SDL_Window* parent = (SDL_Window*)desc.parent->native_;
        // SDL's units: the point in the parent's (its scale included), the size in this one's.
        u32 ps = desc.parent->scale_, own = desc.scale >= 1 && desc.scale <= 8 ? desc.scale : 1;
        int ox = desc.x * (int)ps, oy = desc.y * (int)ps, pw = (int)(desc.width * own), ph = (int)(desc.height * own);
        // Where a program places windows (X11, macOS), SDL leaves a popup where it is asked, cut
        // by the display's edge: kept on the parent's display here, flipped above its point
        // where the bottom would be cut, slid in where a side would. Wayland's compositor does
        // this itself, through SDL's xdg_positioner.
        if (hid_backend_can_place()) {
            int px = 0, py = 0;
            SDL_Rect wa;
            bool known = true;
            for (SDL_Window* up = parent; up && known; up = SDL_GetWindowParent(up)) {
                int ux = 0, uy = 0;
                known = SDL_GetWindowPosition(up, &ux, &uy);
                px += ux;
                py += uy;
            }
            if (known && SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(parent), &wa)) {
                int x = px + ox, y = py + oy, ww = pw, wh = ph;
                if (y + wh > wa.y + wa.h) y = y - wh >= wa.y ? y - wh : wa.y + wa.h - wh;
                if (x + ww > wa.x + wa.w) x = wa.x + wa.w - ww;
                if (x < wa.x) x = wa.x;
                if (y < wa.y) y = wa.y;
                ox = x - px;
                oy = y - py;
            }
        }
        w = SDL_CreatePopupWindow(parent, ox, oy, pw, ph, pf);
        place = false;
    } else {
        u32 own = desc.scale >= 1 && desc.scale <= 8 ? desc.scale : 1;
        w = SDL_CreateWindow(desc.title, (int)(desc.width * own), (int)(desc.height * own), flags);
    }
    if (x11_visual) SDL_ResetHint(SDL_HINT_VIDEO_X11_WINDOW_VISUALID);
    if (!w) {
        KV_ERROR("window", "SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    native_ = w;
    parent_ = desc.parent;
    scale_  = desc.scale >= 1 && desc.scale <= 8 ? desc.scale : 1;
    popup_focused_once_ = popup_asked_ = false;
    popup_unfocused_ = 0;
    surface_    = desc.surface;
    vsync_      = desc.vsync;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(w, &pw, &ph);
    width_   = (u32)pw;
    height_  = (u32)ph;
    focused_ = (SDL_GetWindowFlags(w) & SDL_WINDOW_INPUT_FOCUS) != 0;
    transparent_ = desc.transparent && sdl_composited(w, x11_visual);
    maximized_ = maximized_sent_ = (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) != 0;
    maximize_asked_ = 0;
    if (desc.hidden && !desc.parent) hidden_ |= HiddenByProgram; // KR65: shown by show(true)
    if (desc.above) keep_above(true); // KR68
    if (place) {
        // In SDL's screen coordinates: desktop pixels over this window's scale. Used only if
        // the window there touches a display (one that has gone since the place was kept is
        // not used).
        f32 k = backend_scale();
        int sx = (int)((f32)desc.x / k), sy = (int)((f32)desc.y / k);
        int sw = (int)((f32)width_ / k), sh = (int)((f32)height_ / k);
        bool seen = false;
        int count = 0;
        if (SDL_DisplayID* ids = SDL_GetDisplays(&count)) {
            for (int i = 0; i < count && !seen; ++i) {
                SDL_Rect b;
                if (SDL_GetDisplayBounds(ids[i], &b))
                    seen = sx < b.x + b.w && sx + sw > b.x && sy < b.y + b.h && sy + sh > b.y;
            }
            SDL_free(ids);
        }
        if (seen) SDL_SetWindowPosition(w, sx, sy);
        else KV_INFO("window", "(%d, %d) is on no display now: the desktop places the window", desc.x, desc.y);
        if (!desc.hidden) SDL_ShowWindow(w);
    }
#if KV_LIVE_RESIZE_TIMER
    modal_timer_ = modal_timer_start(this);
#endif
    KV_INFO("window", "opened '%s' %ux%u px%s", desc.title, width_, height_,
            !desc.transparent ? "" : transparent_ ? ", transparent" : ", opaque: nothing composites its alpha; a shape cuts it out");
    return true;
}

void HostWindow::close() {
    if (!native_) return;
#if KV_LIVE_RESIZE_TIMER
    modal_timer_stop(modal_timer_);
    modal_timer_ = nullptr;
#endif
    if (g_x11_grab == this) x11_ungrab();
    SDL_DestroyWindow((SDL_Window*)native_);
    native_ = nullptr;
    width_ = height_ = 0;
    focused_ = false;
    hidden_  = 0;
    hidden_sent_ = WindowHidden::None;
    hid_window_parts_reset(*this);
    KV_INFO("window", "closed");
}

void HostWindow::present_blank() {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w || surface_ != WindowSurface::Software) return;
    SDL_Surface* s = SDL_GetWindowSurface(w);
    if (!s) {
        KV_WARN("window", "SDL_GetWindowSurface failed: %s", SDL_GetError());
        return;
    }
    SDL_FillSurfaceRect(s, nullptr, SDL_MapSurfaceRGB(s, 24, 24, 28));
    SDL_UpdateWindowSurface(w);
}

bool HostWindow::software_frame(SoftwareFrame* out) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w || surface_ != WindowSurface::Software) return false;
    SDL_Surface* s = SDL_GetWindowSurface(w);
    static bool told = false;
    if (!s) {
        if (!told) KV_WARN("window", "SDL_GetWindowSurface failed: %s", SDL_GetError());
        told = true;
        return false;
    }
    bool rgba;
    switch (s->format) {
    case SDL_PIXELFORMAT_XRGB8888: case SDL_PIXELFORMAT_ARGB8888: rgba = false; break; // B, G, R, X (or A) in memory
    case SDL_PIXELFORMAT_XBGR8888: case SDL_PIXELFORMAT_ABGR8888: rgba = true; break;  // R, G, B, X (or A)
    default:
        if (!told) KV_WARN("window", "the window's surface is %s, not 32 bits a pixel: nothing drawn", SDL_GetPixelFormatName(s->format));
        told = true;
        return false;
    }
    // A new surface (the first, or one a resize made) starts with vsync off.
    if (software_vsync_ && software_vsynced_ != s) {
        SDL_SetWindowSurfaceVSync(w, 1);
        software_vsynced_ = s;
    }
    if (SDL_MUSTLOCK(s) && !SDL_LockSurface(s)) return false;
    software_ = s;
    *out = SoftwareFrame{(u8*)s->pixels, (u32)s->w, (u32)s->h, (u32)s->pitch, rgba, false, transparent_ && SDL_ISPIXELFORMAT_ALPHA(s->format)};
    return true;
}

void HostWindow::present_software() {
    SDL_Window* w = (SDL_Window*)native_;
    SDL_Surface* s = (SDL_Surface*)software_;
    if (!w || !s) return;
    if (SDL_MUSTLOCK(s)) SDL_UnlockSurface(s);
    software_ = nullptr;
    SDL_UpdateWindowSurface(w);
}

bool HostWindow::software_vsync(bool on) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w || surface_ != WindowSurface::Software) return false;
    software_vsync_ = on;
    software_vsynced_ = nullptr;
    if (!SDL_GetWindowSurface(w)) return false;
    if (!SDL_SetWindowSurfaceVSync(w, on ? 1 : SDL_WINDOW_SURFACE_VSYNC_DISABLED)) {
        KV_INFO("window", "the window's surface has no vsync (%s): the frame loop paces it", SDL_GetError());
        software_vsync_ = false;
        return false;
    }
    software_vsynced_ = SDL_GetWindowSurface(w);
    return on;
}

void HostWindow::text_input(bool on) {
    if (!native_) return;
    if (on) SDL_StartTextInput((SDL_Window*)native_);
    else SDL_StopTextInput((SDL_Window*)native_);
}

void HostWindow::text_area(rect2 r, f32 caret) {
    if (!native_) return;
    // SDL wants window units; the rect is framebuffer pixels.
    f32 k = backend_scale();
    SDL_Rect rr{(int)(r.x / k), (int)(r.y / k), (int)(r.w / k), (int)(r.h / k)};
    SDL_SetTextInputArea((SDL_Window*)native_, &rr, (int)(caret / k));
}

bool HostWindow::clipboard_get(Array<char>& out) {
    if (!native_ || !SDL_HasClipboardText()) return false;
    char* t = SDL_GetClipboardText();
    if (!t) return false;
    usize n = strlen(t);
    if (n) memcpy(out.push_n((u32)n), t, n);
    SDL_free(t);
    return n > 0;
}

bool HostWindow::clipboard_set(const char* utf8) { return native_ && SDL_SetClipboardText(utf8 ? utf8 : ""); }

void HostWindow::minimize(bool on) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w) return;
    if (on) SDL_MinimizeWindow(w);
    else SDL_RestoreWindow(w);
}

// SDL's return says nothing of the backend's (it is true on Wayland, which sets no flag), so
// the platform is asked first, and the flag read after.
bool hid_window_above(HostWindow& hw, bool on) {
    SDL_Window* w = (SDL_Window*)hw.native_;
    if (!hid_backend_can_place()) return false; // Wayland, and what else gives a program no place
    if (strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0 && !sdl_x11_may_keep_above(w)) return false;
    SDL_SetWindowAlwaysOnTop(w, on);
    return ((SDL_GetWindowFlags(w) & SDL_WINDOW_ALWAYS_ON_TOP) != 0) == on;
}

// Not on Wayland, where SDL asks for activation instead: only the user raises there.
bool hid_window_raise(HostWindow& hw) {
    if (!hid_backend_can_place()) return false;
    const char* was = SDL_GetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED);
    char kept[8] = "";
    if (was) SDL_strlcpy(kept, was, sizeof kept);
    SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0"); // the focus stays where it is
    bool ok = SDL_RaiseWindow((SDL_Window*)hw.native_);
    if (was) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, kept);
    else SDL_ResetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED);
    return ok;
}

// Wayland's xdg_toplevel.set_maximized and its configure's state; X11's _NET_WM_STATE.
bool hid_window_maximize(HostWindow& hw, bool on) {
    SDL_Window* w = (SDL_Window*)hw.native_;
    if (!w) return false;
    return on ? SDL_MaximizeWindow(w) : SDL_RestoreWindow(w);
}

void HostWindow::cursor(CursorShape shape) {
    if (!native_ || (u32)shape >= (u32)CursorShape::Count) return;
    static SDL_Cursor* made[(u32)CursorShape::Count] = {};
    static const SDL_SystemCursor which[] = {SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_POINTER, SDL_SYSTEM_CURSOR_MOVE,
                                             SDL_SYSTEM_CURSOR_EW_RESIZE, SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_NOT_ALLOWED};
    SDL_Cursor*& c = made[(u32)shape];
    if (!c) c = SDL_CreateSystemCursor(which[(u32)shape]);
    if (c) SDL_SetCursor(c);
}

namespace {

// A window with SDL's own frame, where there is one to have (Wayland, libdecor).
bool sdl_framed(const HostWindow& hw) {
    return !hw.parent_ && !(SDL_GetWindowFlags((SDL_Window*)hw.native_) & (SDL_WINDOW_BORDERLESS | SDL_WINDOW_FULLSCREEN));
}

// How far apart those two are, in nanoseconds: 2,000 to 81,000 measured for a cut (GNOME 50,
// SDL 3.4.2), 630,000 and more for a real release with the pointer thrown out of the window
// in the same pump, whose time is the compositor's.
constexpr u64 kCutGap = 200000;

// Wayland: whether a button came up because the pointer went onto the window's frame, not
// because it was let go. SDL lets every button go and then says the pointer left, in one
// handler: the ups and the leave are next to each other in its queue, at one time.
bool sdl_cut_release(const HostWindow& hw, const SDL_Event& up) {
    if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") != 0 || !sdl_framed(hw) || SDL_GetWindowMouseGrab((SDL_Window*)hw.native_)) return false;
    SDL_Event next[8];
    int n = SDL_PeepEvents(next, 8, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
    int i = 0;
    while (i < n && next[i].type == SDL_EVENT_MOUSE_BUTTON_UP) ++i;
    return i < n && next[i].type == SDL_EVENT_WINDOW_MOUSE_LEAVE && next[i].window.windowID == up.button.windowID &&
           next[i].window.timestamp - up.button.timestamp < kCutGap;
}

// (x, y) one unit past the window's nearest edge: where a cut drag went, as near as is known.
void sdl_past_edge(const HostWindow& hw, f32* x, f32* y) {
    int ww = 0, wh = 0;
    if (!SDL_GetWindowSize((SDL_Window*)hw.native_, &ww, &wh)) return;
    f32 l = *x, t = *y, r = (f32)ww - *x, b = (f32)wh - *y;
    if (l <= t && l <= r && l <= b) *x = -1.0f;
    else if (r <= t && r <= b)      *x = (f32)ww + 1.0f;
    else if (t <= b)                *y = -1.0f;
    else                            *y = (f32)wh + 1.0f;
}

} // namespace

// A drag that leaves the window. Where SDL captures (X11, macOS) it is asked to. Wayland has
// no capture: the compositor keeps sending a held button's motion to the surface that was
// pressed, wherever the pointer is, and SDL (3.4) passes it on, so nothing is taken there and
// the pointer goes free (KR73). But for a window with SDL's own frame (libdecor, on GNOME):
// the frame is surfaces of its own, and mutter moves the pointer onto them mid-press, which
// SDL takes as the pointer leaving and lets go of its buttons (sdl_cut_release). There, and if
// the press asks (`hold`), the pointer is confined to the window while the button is down: the
// drag goes on, the cursor held at the edge, until the release.
bool HostWindow::capture_mouse(bool on, bool hold) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w) return false;
    if (strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0 && xi_up()) {
        bool ok = SDL_CaptureMouse(on); // SDL's own word for it: motion outside the window is the window's
        if (!on) x11_ungrab();
        else ok = x11_grab(*this) || ok;
        return ok;
    }
    if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") != 0) return SDL_CaptureMouse(on);
    bool framed = sdl_framed(*this);
    if (on && framed && !hold) return false;
    if (on && !framed) return true;
    return SDL_SetWindowMouseGrab(w, on);
}

// Framebuffer pixels per window unit (2 on a scaled desktop); 1 when SDL has no answer.
f32 HostWindow::backend_scale() const {
    int ww = 0, wh = 0;
    if (!native_ || !SDL_GetWindowSize((SDL_Window*)native_, &ww, &wh) || ww <= 0) return 1.0f;
    return (f32)width_ / (f32)ww;
}

f32 HostWindow::pixel_scale() const { return backend_scale() * (f32)scale_; }

bool HostWindow::set_scale(u32 n) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w || n < 1 || n > 8) return false;
    if (n == scale_) return true;
    int ww = 0, wh = 0;
    if (!SDL_GetWindowSize(w, &ww, &wh)) return false;
    // Its size in the program's units, kept: drawn n times its units now.
    int uw = (ww + (int)scale_ / 2) / (int)scale_, uh = (wh + (int)scale_ / 2) / (int)scale_;
    u32 from = scale_;
    scale_ = n;
    hid_bounds_loosen(*this, from);
    return SDL_SetWindowSize(w, uw * (int)n, uh * (int)n);
}

namespace {

// KV_TRACE_MOUSE=1 in the environment: what SDL says of the pointer at the window's edge
// (entering and leaving, buttons, motion outside it), for a drag that stops there.
bool trace_mouse() {
    static int on = -1;
    if (on < 0) { const char* v = SDL_getenv("KV_TRACE_MOUSE"); on = v && *v && *v != '0'; }
    return on != 0;
}

// The window an event is for: the open HostWindow whose SDL window has the event's window
// id. The main one for an event that names none (a quit, a pad, the wake); null for one
// whose window is already closed.
HostWindow* event_window(HostWindow& main, const SDL_Event& e) {
    SDL_WindowID id = 0;
    if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) id = e.window.windowID;
    else switch (e.type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: id = e.key.windowID; break;
    case SDL_EVENT_TEXT_INPUT:    id = e.text.windowID; break;
    case SDL_EVENT_TEXT_EDITING:  id = e.edit.windowID; break;
    case SDL_EVENT_MOUSE_MOTION:  id = e.motion.windowID; break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: id = e.button.windowID; break;
    case SDL_EVENT_MOUSE_WHEEL:   id = e.wheel.windowID; break;
    default: break;
    }
    if (!id) return &main;
    SDL_Window* sw = SDL_GetWindowFromID(id);
    for (u32 i = 0; sw && i < KV_WINDOWS; ++i)
        if (HostWindow* h = hid_window(i); h && h->native_ == sw) return h;
    return nullptr;
}

// The pointer on the desktop, where a program may know it (KR42): SDL's global state at the
// pointer's own events, in the window's pixels.
void desktop_pointer(const HostWindow& w, MouseState& m) {
    m.desktop = hid_backend_can_place();
    if (!m.desktop) return;
    f32 gx = 0.0f, gy = 0.0f;
    SDL_GetGlobalMouseState(&gx, &gy);
    f32 k = w.backend_scale();
    m.desktop_x = gx * k;
    m.desktop_y = gy * k;
}

// One OS event into bus events and raw input: pump's and drain's, always on the main
// window, whose queue is every window's.
void translate(HostWindow& main, const SDL_Event& e, EventBus& bus, Input& input) {
        HostWindow* to = event_window(main, e);
        if (!to) return;
        HostWindow& w = *to;
        u8 id = w.id_;
        if (trace_mouse()) {
            switch (e.type) {
            case SDL_EVENT_WINDOW_MOUSE_ENTER: KV_INFO("input", "trace: the pointer entered the window"); break;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE: KV_INFO("input", "trace: the pointer left the window"); break;
            case SDL_EVENT_WINDOW_FOCUS_LOST: KV_INFO("input", "trace: the window lost the focus"); break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                KV_INFO("input", "trace: button %u %s at (%.0f, %.0f)", e.button.button, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? "down" : "up", e.button.x, e.button.y);
                break;
            case SDL_EVENT_MOUSE_MOTION: {
                int ww = 0, wh = 0;
                SDL_GetWindowSize((SDL_Window*)w.native_, &ww, &wh);
                if (e.motion.x < 0 || e.motion.y < 0 || e.motion.x >= ww || e.motion.y >= wh)
                    KV_INFO("input", "trace: motion outside the window at (%.0f, %.0f), buttons %x", e.motion.x, e.motion.y, e.motion.state);
                else if (e.motion.x == 0 || e.motion.y == 0 || e.motion.x == ww - 1 || e.motion.y == wh - 1)
                    KV_INFO("input", "trace: motion at the window's edge (%.0f, %.0f), buttons %x", e.motion.x, e.motion.y, e.motion.state);
                break;
            }
            default: break;
            }
        }
        if (g_wake_event && e.type == g_wake_event) { atomic_store(&main.wake_queued_, 0u, MO_RELEASE); return; }
        // How long a press waited for the pump, from SDL's stamp (the OS's, on its clock).
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { ++main.downs_; main.down_window_ = id; } // the popups (hid_popups)
        if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            u64 now = SDL_GetTicksNS();
            main.input_delay_ = e.common.timestamp && e.common.timestamp <= now ? (f64)(now - e.common.timestamp) * 1e-9 : 0.0;
        }
        switch (e.type) {
        case SDL_EVENT_QUIT:
            bus.emit(CloseRequested{0});
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            bus.emit(CloseRequested{id});
            break;

        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            u32 nw = (u32)e.window.data1, nh = (u32)e.window.data2;
            if (nw != w.width_ || nh != w.height_) {
                w.width_  = nw;
                w.height_ = nh;
                if (w.shape_.len) hid_window_shape(w); // the mask, scaled to the new size
                // Bounds are pixels, SDL's are window units: a new scale changes them.
                if ((w.bounds_[0] | w.bounds_[1] | w.bounds_[2] | w.bounds_[3]) && w.backend_scale() != w.bounds_scale_) hid_window_bounds(w);
                bus.emit(WindowResized{nw, nh, id});
            }
            break;
        }

        // Seen or not (KR21). Wayland has no minimized state to report; GNOME and KDE say a
        // surface is suspended, which SDL gives as occluded.
        case SDL_EVENT_WINDOW_MOVED: // KR42: in desktop pixels, where a client is told its position
            if (hid_backend_can_place()) {
                f32 k = w.backend_scale();
                bus.emit(WindowMoved{(i32)((f32)e.window.data1 * k), (i32)((f32)e.window.data2 * k), id});
            }
            break;
        case SDL_EVENT_WINDOW_MINIMIZED: w.set_hidden(bus, HostWindow::HiddenMinimized, true); break;
        case SDL_EVENT_WINDOW_RESTORED:  // from minimized or from maximized: neither now
            w.set_hidden(bus, HostWindow::HiddenMinimized, false);
            w.set_maximized(false);
            break;
        case SDL_EVENT_WINDOW_MAXIMIZED: // KR63: told at the pump's end, after its resize
            w.set_hidden(bus, HostWindow::HiddenMinimized, false);
            w.set_maximized(true);
            break;
        case SDL_EVENT_WINDOW_HIDDEN:
            w.set_hidden(bus, HostWindow::HiddenUnmapped, true);
            if (w.parent_ && !w.popup_asked_) { w.popup_asked_ = true; bus.emit(CloseRequested{id}); } // taken away by the compositor (Wayland's popup_done)
            break;
        case SDL_EVENT_WINDOW_SHOWN:     w.set_hidden(bus, HostWindow::HiddenUnmapped, false); break;
        case SDL_EVENT_WINDOW_OCCLUDED:  w.set_hidden(bus, HostWindow::HiddenOccluded, true); break;
        case SDL_EVENT_WINDOW_EXPOSED:   w.set_hidden(bus, HostWindow::HiddenOccluded, false); break;

        case SDL_EVENT_WINDOW_MOUSE_ENTER:
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: g_x11_regrab = true; break;

        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            w.focused_ = true;
            g_x11_regrab = true;
            if (w.parent_) w.popup_focused_once_ = true;
            bus.emit(FocusChanged{true, id});
            break;

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            w.focused_ = false;
            g_x11_regrab = true;
            {
                // Keys released while unfocused never report an up edge. The buttons of a press
                // in another of the program's windows, which may be what took the focus, stay.
                u8 held = input.raw.mouse.window != id ? input.raw.mouse.buttons : 0;
                input.raw.clear();
                input.raw.mouse.buttons = held;
            }
            bus.emit(FocusChanged{false, id});
            break;

        case SDL_EVENT_TEXT_INPUT:
            input_typed(bus, input, e.text.text);
            break;

        case SDL_EVENT_TEXT_EDITING: {
            // An input method composing: its text and where its caret is, in bytes.
            TextComposing tc{};
            const char* src = e.edit.text ? e.edit.text : "";
            usize sl = strlen(src);
            usize n = utf8_prefix(src, sl < sizeof tc.text - 1 ? sl : sizeof tc.text - 1);
            memcpy(tc.text, src, n);
            // SDL counts in code points: turn them into bytes of what was kept.
            auto bytes_at = [&](i32 cps) { const char* p = tc.text; for (i32 k = 0; k < cps && *p; ++k) utf8_next(p); return (u32)(p - tc.text); };
            tc.caret = bytes_at(e.edit.start < 0 ? 0 : e.edit.start);
            tc.selection = e.edit.length > 0 ? bytes_at(e.edit.start + e.edit.length) - tc.caret : 0;
            bus.emit(tc);
            break;
        }

        case SDL_EVENT_KEY_DOWN: {
            Key k = key_from_scancode((u32)e.key.scancode);
            if (k == Key::Backspace) ++input.raw.backspaces; // repeats too: holding it erases
            if (k == Key::Unknown) break;
            input.raw.set(k, true);
            bus.emit(KeyDown{k, 0, e.key.repeat});
            break;
        }

        case SDL_EVENT_KEY_UP: {
            Key k = key_from_scancode((u32)e.key.scancode);
            if (k == Key::Unknown) break;
            input.raw.set(k, false);
            bus.emit(KeyUp{k, 0});
            break;
        }

        // SDL reports the pointer in window units; the engine works in framebuffer pixels.
        case SDL_EVENT_MOUSE_MOTION: {
            f32 s = w.backend_scale();
            MouseState& m = input.raw.mouse;
            f32 nx = e.motion.x * s, ny = e.motion.y * s;
            bool into = m.window != id; // into another window: its pixels, so no travel
            bus.emit(MouseMoved{nx, ny, into ? 0.0f : e.motion.xrel * s, into ? 0.0f : e.motion.yrel * s, id});
            m.window = id;
            m.x = nx; m.y = ny;
            desktop_pointer(w, m);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            MouseButton b;
            switch (e.button.button) {
            case SDL_BUTTON_LEFT:   b = MouseButton::Left; break;
            case SDL_BUTTON_MIDDLE: b = MouseButton::Middle; break;
            case SDL_BUTTON_RIGHT:  b = MouseButton::Right; break;
            case SDL_BUTTON_X1:     b = MouseButton::X1; break;
            case SDL_BUTTON_X2:     b = MouseButton::X2; break;
            default: goto done;
            }
            {
                f32 s = w.backend_scale();
                MouseState& m = input.raw.mouse;
                m.window = id;
                bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                f32 bx = e.button.x, by = e.button.y;
                if (!down && sdl_cut_release(w, e)) sdl_past_edge(w, &bx, &by); // not where it was pressed: no click
                m.x = bx * s; m.y = by * s;
                desktop_pointer(w, m);
                m.set(b, down);
                if (down) bus.emit(MouseButtonDown{b, m.x, m.y, id});
                else      bus.emit(MouseButtonUp{b, m.x, m.y, id});
            }
        done:
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            input.raw.mouse.wheel += e.wheel.y;
            bus.emit(MouseWheel{e.wheel.x, e.wheel.y, id});
            break;
        }

        default:
            input_gamepad_event(&e, bus, input); // pads arrive on the same queue
            break;
        }
}

} // namespace

void HostWindow::pump(EventBus& bus, Input& input) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) translate(*this, e, bus, input);
    x11_grab_keep(input);
}

// SDL_PeepEvents takes from SDL's queue without pumping the OS for more.
void HostWindow::drain(EventBus& bus, Input& input) {
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) translate(*this, e, bus, input);
}

// SDL's wait with no event to fill leaves what came queued for the pump. It takes whole
// milliseconds: rounded up, so a wait does not end just short of the time it was given.
bool HostWindow::wait(f64 seconds) {
    if (seconds <= 0.0) return false;
    f64 ms = seconds * 1000.0 + 0.999;
    return SDL_WaitEventTimeout(nullptr, ms >= 2.0e9 ? 2000000000 : (Sint32)ms);
}

// One wake queued at most: the next pump takes it, and a wake after that queues another.
void HostWindow::wake() {
    if (!g_wake_event || atomic_exchange(&wake_queued_, 1u, MO_ACQ_REL)) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = g_wake_event;
    if (!SDL_PushEvent(&e)) atomic_store(&wake_queued_, 0u, MO_RELEASE);
}

void HostWindow::on_modal(void (*fn)(void* ctx), void* ctx) {
    modal_fn_  = fn;
    modal_ctx_ = ctx;
}

bool hid_backend_holds_unfocused() { return false; }
u32  hid_backend_windows() { return KV_WINDOWS; }

// Wayland gives a client no position and takes none (KR42); X11 and macOS do.
bool hid_backend_can_place() {
    const char* driver = SDL_GetCurrentVideoDriver();
    return !driver || strcmp(driver, "wayland") != 0;
}

// SDL's screen coordinates, in this window's pixels: its pixel_scale times them.
bool HostWindow::position(i32* x, i32* y) const {
    SDL_Window* w = (SDL_Window*)native_;
    int px = 0, py = 0;
    if (!w || !hid_backend_can_place() || !SDL_GetWindowPosition(w, &px, &py)) return false;
    // SDL gives a popup's place relative to its parent: the desktop's, as for any window.
    for (SDL_Window* up = SDL_GetWindowParent(w); up; up = SDL_GetWindowParent(up)) {
        int ux = 0, uy = 0;
        if (!SDL_GetWindowPosition(up, &ux, &uy)) return false;
        px += ux;
        py += uy;
    }
    f32 k = backend_scale();
    *x = (i32)((f32)px * k);
    *y = (i32)((f32)py * k);
    return true;
}

bool HostWindow::move_to(i32 x, i32 y) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w || !hid_backend_can_place()) return false;
    f32 k = backend_scale();
    return SDL_SetWindowPosition(w, (int)((f32)x / k), (int)((f32)y / k));
}

// In SDL's screen coordinates, as the size was given at open.
bool HostWindow::resize(u32 w, u32 h) {
    SDL_Window* win = (SDL_Window*)native_;
    if (!win || !w || !h) return false;
    f32 k = backend_scale();
    int sw = (int)((f32)w / k + 0.5f), sh = (int)((f32)h / k + 0.5f);
    return SDL_SetWindowSize(win, sw > 0 ? sw : 1, sh > 0 ? sh : 1);
}

bool HostWindow::display_bounds(rect2* out) const {
    SDL_Window* w = (SDL_Window*)native_;
    SDL_Rect r;
    if (!w || !SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(w), &r)) return false;
    f32 k = backend_scale();
    *out = rect2{(f32)r.x * k, (f32)r.y * k, (f32)r.w * k, (f32)r.h * k};
    return true;
}

// SDL's hide and show; SDL then says WINDOW_HIDDEN and _SHOWN, which mark it unmapped too.
void HostWindow::show(bool on) {
    SDL_Window* w = (SDL_Window*)native_;
    if (!w) return;
    if (!on && g_x11_grab == this) x11_ungrab();
    if (on) SDL_ShowWindow(w); else SDL_HideWindow(w);
    // X11's manager drops a window's state as it is hidden, and SDL gives it only a change.
    if (on && above_) { SDL_SetWindowAlwaysOnTop(w, false); SDL_SetWindowAlwaysOnTop(w, true); }
    hidden_ = on ? (u8)(hidden_ & ~HiddenByProgram) : (u8)(hidden_ | HiddenByProgram);
}
bool HostWindow::touch_screen() const { return false; }

int platform_app_main(int argc, char** argv, int (*run)(int argc, char** argv, void* ctx), void* ctx) {
    return run(argc, argv, ctx);
}

} // namespace kv
