#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_static3(kv::TestCtx&);
void test_lok_level(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_static3(c);
    test_lok_level(c);
    kv::mem_shutdown();
    return kv::test_report(c, "lok_tests");
}
