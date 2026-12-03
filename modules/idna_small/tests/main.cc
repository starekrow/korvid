// idna with the small tables (net slice 1, N11): what the list answers is what the full
// tables answer, for every line of Unicode's IdnaTestV2.txt and under a fuzz loop, and the
// rest is refused by name. This binary links idna_full as well, to ask it.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_idna_small(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_idna_small(c);
    int rc = kv::test_report(c, "idna_small_tests");
    kv::mem_shutdown();
    return rc;
}
