// Korvid net_tls: the engine module, whose startup installs this OS's backend (net_tls_use).
// Nothing is loaded until the first TLS context: OpenSSL's dlopen waits for it.
#include "korvid/net_tls/module.h"

namespace kv {

#if (!defined(__linux__) && !defined(_WIN32)) || defined(__ANDROID__)
const NetTlsBackend* net_tls_os() { return nullptr; }
void net_tls_library_names(const char*, const char*) {}
#endif

namespace {

bool tls_startup(Engine&, ModuleInstance&) {
    if (const NetTlsBackend* b = net_tls_os()) net_tls_use(b);
    return true;
}

} // namespace

KV_MODULE_DEFINE(net_tls_module) = {.name = "net_tls", .startup = tls_startup};

} // namespace kv
