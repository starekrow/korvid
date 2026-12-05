// net_tls (net slice 3): the OS's TLS behind net's streams, against tests/data's certificates.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_tls(kv::TestCtx&);
void test_tls_soak(kv::TestCtx&);
void test_tls_engine(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_tls(c);
    test_tls_engine(c);
    test_tls_soak(c); // KV_FUZZ_SECONDS only
    int rc = kv::test_report(c, "net_tls_tests");
    kv::mem_shutdown();
    return rc;
}
