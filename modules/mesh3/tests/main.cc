#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_shapes3(kv::TestCtx&);
void test_mesh3_extract(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_shapes3(c);
    test_mesh3_extract(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "mesh3_tests");
}
