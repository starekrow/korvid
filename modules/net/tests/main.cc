// net (net slice 2): the provider on the queue, its thread, and what it does. This binary
// links idna with no table: a name that needs one is refused in idna's words.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_lookup(kv::TestCtx&);
void test_conn(kv::TestCtx&);
void test_names(kv::TestCtx&);
void test_listen(kv::TestCtx&);
void test_engine(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_lookup(c);
    test_engine(c);
    test_names(c);
    test_conn(c);
    test_listen(c);
    int rc = kv::test_report(c, "net_tests");
    kv::mem_shutdown();
    return rc;
}
