#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_camera3(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_camera3(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "camera3_tests");
}
