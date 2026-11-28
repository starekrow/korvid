// Asset paths of any length (engine slice 15, P2): a blob whose path is 5,000 bytes, read
// through a directory mounted at a prefix of nearly that length, is one asset however the path
// is spelled, found by it, reloaded by it, and named whole by its record.
#include "korvid/asset/blob.h"
#include "korvid/asset/module.h"
#include "korvid/asset/reload.h"
#include "korvid/core/engine.h"
#include "korvid/core/path.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include <string.h>

void test_long_paths(kv::TestCtx& c) {
    using namespace kv;
    c.begin("asset long paths");
    LocalPath dir, prefix, path, spelled, file;
    KV_CHECK(c, io_make_temp_dir("kv-asset-long", dir));
    for (u32 i = 0; prefix.len() < 4980; ++i) prefix.appendf("seg%05u/", i);
    path.set(prefix.c_str(), prefix.len());
    while (path.len() < 5000 - 4) path.append('b');
    path.append(".txt");
    // The same path with a "./" and a doubled separator in it: one asset.
    spelled.setf("./%.*s//%s", (int)(prefix.len() - 1), prefix.c_str(), path.c_str() + prefix.len());
    file.setf("%s/%s", dir.c_str(), path.c_str() + prefix.len());
    KV_CHECK(c, path.len() == 5000 && io_write_file(file.c_str(), "long", 4));

    const ModuleDesc* const list[] = {&platform_module, &asset_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KV_CHECK(c, platform_io(e)->mount(dir.c_str(), prefix.c_str(), IoQueue::IoMountHeld));
    Handle h = asset_load_blob(e, path.c_str());
    const BlobAsset* b = nullptr;
    for (u32 i = 0; i < 2000; ++i) {
        platform_pump(e);
        engine_frame(e, 1.0 / 60.0);
        b = asset_blob(e, h);
        if (b && b->state != AssetState::Pending) break;
        time_sleep(0.001);
    }
    KV_CHECK(c, b && b->state == AssetState::Ready && b->size == 4 && !memcmp(b->data, "long", 4));
    KV_CHECK(c, b && b->path.len() == 5008 && !strncmp(b->path.c_str(), "/assets/", 8) && !strcmp(b->path.c_str() + 8, path.c_str())); // its path in the tree
    KV_CHECK(c, asset_load_blob(e, spelled.c_str()) == h);
    KV_CHECK(c, asset_reload(e, spelled.c_str()) == 1);
    engine_shutdown(e);
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}
