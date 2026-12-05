// Korvid net_tls: TLS for net's connections (README.md). Name it in a module's deps beside
// net and a request's `tls` (net.h) is honoured; there is nothing to call. Without it, a
// request with `tls` fails Err::NoTls with a log line that names this module.
#pragma once
#include "korvid/core/module.h"
#include "korvid/net/tls_backend.h"

namespace kv {

KV_MODULE_DECLARE(net_tls_module);

} // namespace kv
