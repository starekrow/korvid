#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_model3(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_model3(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "model3_tests");
}
