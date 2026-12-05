#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_particle3_sim(kv::TestCtx&);
void test_particle3_module(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_particle3_sim(c);
    test_particle3_module(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "particle3_tests");
}
