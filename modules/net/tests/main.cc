// net (net slices 2 and 3): the provider on the queue, its thread, and what it does. This
// binary links idna with no table: a name that needs one is refused in idna's words.
//
// Every suite runs twice: as it is, then with every connection and listener through an
// identity TLS filter (net slice 3, T3), which must change nothing a test can see.
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_lookup(kv::TestCtx&);
void test_conn(kv::TestCtx&);
void test_names(kv::TestCtx&);
void test_listen(kv::TestCtx&);
void test_splice(kv::TestCtx&);
void test_soak(kv::TestCtx&);
void test_engine(kv::TestCtx&);
void test_tls_seam(kv::TestCtx&);
void test_guest(kv::TestCtx&);
namespace kv { struct NetTlsBackend; void net_tls_use(const NetTlsBackend*); void net_tls_every_connection(bool); }
const kv::NetTlsBackend* test_identity_tls();
bool test_identity_tls_clean();

void run_all(kv::TestCtx& c) {
    test_lookup(c);
    test_engine(c);
    test_names(c);
    test_conn(c);
    test_listen(c);
    test_splice(c);
    test_guest(c);
    test_soak(c); // KV_FUZZ_SECONDS only
}

int main() {
    kv::TestCtx c;
    run_all(c);
    test_tls_seam(c);
    KV_INFO("test", "net_tests: every suite again, every connection through the identity TLS filter");
    kv::net_tls_use(test_identity_tls());
    kv::net_tls_every_connection(true);
    run_all(c);
    kv::net_tls_every_connection(false);
    kv::net_tls_use(nullptr);
    KV_CHECK(c, test_identity_tls_clean());
    int rc = kv::test_report(c, "net_tests");
    kv::mem_shutdown();
    return rc;
}
