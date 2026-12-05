// Korvid http: the engine module. Its startup adds http's provider to the platform's queue
// and its guest to net's thread; nothing runs until a request.
#include "korvid/http/http.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/platform/module.h"

namespace kv {

namespace {

bool http_startup(Engine& e, ModuleInstance&) {
    IoQueue* q = platform_io(e);
    if (!q) { KV_ERROR("http", "no platform queue to attach to"); return false; }
    HttpConfig cfg;
    cfg.requests = 256;
    return http_attach(*q, nullptr, cfg);
}

void http_shutdown(Engine& e, ModuleInstance&) {
    if (IoQueue* q = platform_io(e)) http_detach(*q);
}

} // namespace

KV_MODULE_DEFINE(http_module) = {
    .name     = "http",
    .startup  = http_startup,
    .shutdown = http_shutdown,
};

} // namespace kv
