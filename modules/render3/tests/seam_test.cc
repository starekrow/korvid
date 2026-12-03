// The seam: with render3 up, every backend the build binds has its 3D pass installed.
#include "korvid/render3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

void test_render3_seam(kv::TestCtx& c) {
    using namespace kv;
    c.begin("render3 seam");
    KV_CHECK(c, render3_backends() == 0);
    const ModuleDesc* const list[] = {&render3_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KV_CHECK(c, render3_backends() == KV_BIND_RENDER_COUNT);
    engine_shutdown(e);
}
