// The CPU renderer backend's 3D half (render3; docs/design/render3-seam.md). Compiled alone, out
// of the backend's unity file: nothing in the backend refers to it, so a program that does
// not link render3, which calls r3_install and r3_world, links none of it. For now it keeps
// the 3D world (korvid/render/world3.h) and draws no view: 3D slice 1 draws here in its
// milestone 4.
#include "renderer_internal.h"
#include "korvid/render/world3.h"
#include <new>

namespace kv { namespace rb_cpu {

namespace {

RenderWorld3* g_world = nullptr; // one renderer a process

bool frame3(Renderer* r, FrameInFlight*, const RenderView&, Rc3Point at, i32*) {
    if (at == Rc3Point::Destroy && g_world) {
        rw3_free(*g_world);
        g_world->~RenderWorld3();
        free_in(r->general, g_world, sizeof(RenderWorld3));
        g_world = nullptr;
    }
    return false; // no 3D view drawn yet
}

} // namespace

void r3_install() { rc_hook3 = &frame3; }

bool r3_supported() { return false; }

RenderWorld3* r3_world(Renderer* r) {
    if (g_world) return g_world;
    r3_install();
    void* p = alloc_in(r->general, sizeof(RenderWorld3), alignof(RenderWorld3));
    if (!p) return nullptr;
    g_world = new (p) RenderWorld3();
    if (!rw3_init(*g_world, r->general)) { KV_ERROR(KV_RB_NAME, "the 3D world could not be made"); return nullptr; }
    g_world->frames_in_flight = kFramesInFlight;
    return g_world;
}

} } // namespace kv::rb_cpu
