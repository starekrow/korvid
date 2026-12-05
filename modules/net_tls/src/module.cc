// Korvid net_tls: the engine module. Its startup installs this OS's backend (net_tls_use);
// net slice 3 builds them from milestone 2 (OpenSSL) and 6 (SChannel). Until then it
// installs nothing, and a request with `tls` fails Err::NoTls as without the module.
#include "korvid/net_tls/module.h"

namespace kv {

KV_MODULE_DEFINE(net_tls_module) = {.name = "net_tls"};

} // namespace kv
