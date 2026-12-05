#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_decal3_module(kv::TestCtx&);
void test_decal3_blob(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_decal3_module(c);
    test_decal3_blob(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "decal3_tests");
}
