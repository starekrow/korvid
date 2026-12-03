// render3's startup: the seam (docs/design/render3-seam.md). Each bound backend's 3D half
// is an object its library holds but nothing in the backend calls; r3_install, here, is
// the one reference to it, and sets that backend's hook. A program without this module
// never makes the call, so the linker leaves the 3D halves out of it.
#include "korvid/render3/module.h"

namespace kv {

#ifdef KV_BIND_RENDER_RENDERER_VULKAN
namespace rb_vk { void r3_install(); }
#endif
#ifdef KV_BIND_RENDER_RENDERER_METAL
namespace rb_mt { void r3_install(); }
#endif
#ifdef KV_BIND_RENDER_RENDERER_D3D12
namespace rb_d3d { void r3_install(); }
#endif
#ifdef KV_BIND_RENDER_RENDERER_CPU
namespace rb_cpu { void r3_install(); }
#endif

namespace {

u32 g_installed = 0;

bool render3_startup(Engine&, ModuleInstance&) {
    g_installed = 0;
#ifdef KV_BIND_RENDER_RENDERER_VULKAN
    rb_vk::r3_install(); ++g_installed;
#endif
#ifdef KV_BIND_RENDER_RENDERER_METAL
    rb_mt::r3_install(); ++g_installed;
#endif
#ifdef KV_BIND_RENDER_RENDERER_D3D12
    rb_d3d::r3_install(); ++g_installed;
#endif
#ifdef KV_BIND_RENDER_RENDERER_CPU
    rb_cpu::r3_install(); ++g_installed;
#endif
    return true;
}

} // namespace

KV_MODULE_DEFINE(render3_module) = {
    .name    = "render3",
    .startup = render3_startup,
};

u32 render3_backends() { return g_installed; }

} // namespace kv
