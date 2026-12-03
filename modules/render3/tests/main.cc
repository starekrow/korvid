#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_render3_seam(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_render3_seam(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "render3_tests");
}
