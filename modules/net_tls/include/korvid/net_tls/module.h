// Korvid net_tls: TLS for net's connections (README.md). Name it in a module's deps beside
// net and a request's `tls` (net.h) is honoured; there is nothing to call. Without it, a
// request with `tls` fails Err::NoTls with a log line that names this module. A tool with no
// engine installs the backend itself, at its start:
//
//   net_tls_use(net_tls_os());
#pragma once
#include "korvid/core/module.h"
#include "korvid/net/tls_backend.h"

namespace kv {

KV_MODULE_DECLARE(net_tls_module);

// This OS's backend: OpenSSL 3 on Linux, found with dlopen at its first context (net slice
// 3), SChannel on Windows (its milestone 6), and the platform's SSLEngine over JNI on
// Android (slice 5); null where there is none yet (Apple, until slice 5).
const NetTlsBackend* net_tls_os();

// ---- For tests ---------------------------------------------------------------------------
// Linux: the library names dlopen is asked for (null: libssl.so.3 and libcrypto.so.3), so a
// test can make them missing. Only before the first context loads them: once loaded, the
// library stays. Elsewhere it does nothing.
void net_tls_library_names(const char* ssl, const char* crypto);

} // namespace kv
