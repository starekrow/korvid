// net_tls (net slice 3): the OS's TLS behind net's streams, against tests/data's certificates.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_tls(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_tls(c);
    int rc = kv::test_report(c, "net_tls_tests");
    kv::mem_shutdown();
    return rc;
}
