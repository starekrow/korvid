// idna with the full tables (net slice 1, N10, N11): NFC against every line of Unicode's
// NormalizationTest.txt, names against every line of its IdnaTestV2.txt, the same again
// with the small tables linked beside them, and a fuzz loop.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_nfc(kv::TestCtx&);
void test_uts46(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_nfc(c);
    test_uts46(c);
    int rc = kv::test_report(c, "idna_full_tests");
    kv::mem_shutdown();
    return rc;
}
