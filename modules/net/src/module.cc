// Korvid net: the engine module. Its startup adds the provider to the platform's queue;
// nothing else happens, and no thread starts, until a request (net.h).
#include "net_internal.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/cli.h"
#include "korvid/platform/module.h"

namespace kv {

namespace {

int g_watch_owner; // whose watch the queue's wake is stated under: the module's

bool net_startup(Engine& e, ModuleInstance&) {
    IoQueue* q = platform_io(e);
    if (!q) { KV_ERROR("net", "no platform queue to attach to"); return false; }
    if (!net_attach(*q, nullptr, 1024)) return false; // requests out at once: the pool is reserved, not committed
    // The thread wakes a loop asleep in platform_wait when it finishes something or bytes
    // arrive: the queue's wake, which this sets. No thread, and no cost, until a request.
    PlatformWatch w(e);
    w.add(*q);
    platform_watch(e, &g_watch_owner, w);
    return true;
}

void net_shutdown(Engine& e, ModuleInstance&) {
    platform_unwatch(e, &g_watch_owner);
    if (IoQueue* q = platform_io(e)) net_detach(*q);
}

constinit const CliMountDesc k_mounts[] = {
    {.path = "/net", .list = net_mount_list, .describe = net_mount_describe},
};

} // namespace

KV_MODULE_DEFINE(net_module) = {
    .name     = "net",
    .mounts   = k_mounts,
    .startup  = net_startup,
    .shutdown = net_shutdown,
};

} // namespace kv
