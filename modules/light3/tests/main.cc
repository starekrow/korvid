#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_light3_extract(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_light3_extract(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "light3_tests");
}
