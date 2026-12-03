// idna alone: Punycode, the ASCII path, and the refusal of what needs tables (net slice 1,
// N9 to N11). This binary links no table module: that is what it tests.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_punycode(kv::TestCtx&);
void test_idna_ascii(kv::TestCtx&);
void test_idna_no_tables(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_punycode(c);
    test_idna_ascii(c);
    test_idna_no_tables(c);
    int rc = kv::test_report(c, "idna_tests");
    kv::mem_shutdown();
    return rc;
}
