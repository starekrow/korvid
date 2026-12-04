// Korvid net: the engine module. Its startup adds the provider to the platform's queue;
// nothing else happens, and no thread starts, until a request (net.h).
#include "net_internal.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/platform/module.h"

namespace kv {

namespace {

bool net_startup(Engine& e, ModuleInstance&) {
    IoQueue* q = platform_io(e);
    if (!q) { KV_ERROR("net", "no platform queue to attach to"); return false; }
    return net_attach(*q, nullptr);
}

void net_shutdown(Engine& e, ModuleInstance&) {
    if (IoQueue* q = platform_io(e)) net_detach(*q);
}

} // namespace

KV_MODULE_DEFINE(net_module) = {
    .name     = "net",
    .startup  = net_startup,
    .shutdown = net_shutdown,
};

} // namespace kv
