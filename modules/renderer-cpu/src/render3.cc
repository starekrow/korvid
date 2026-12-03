// The CPU renderer backend's 3D half (render3; docs/design/render3-seam.md). Compiled alone, out
// of the backend's unity file: nothing in the backend refers to it, so a program that does
// not link render3, which calls r3_install, links none of it. 3D slice 1 fills it in
// milestone by milestone; for now it draws no 3D view.
#include "renderer_internal.h"

namespace kv { namespace rb_cpu {

namespace {

bool frame3(Renderer*, FrameInFlight&, const RenderView&, Rc3Point, i32*) {
    return false; // no 3D view yet
}

} // namespace

void r3_install() { rc_hook3 = &frame3; }

} } // namespace kv::rb_cpu
