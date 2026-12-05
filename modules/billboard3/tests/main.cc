#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_billboard3_extract(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_billboard3_extract(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "billboard3_tests");
}
