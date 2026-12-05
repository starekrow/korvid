#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_mok_packing(kv::TestCtx&);
void test_mok_file(kv::TestCtx&);
void test_mok_skins(kv::TestCtx&);
void test_ktex(kv::TestCtx&);
void test_eok(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_mok_packing(c);
    test_mok_file(c);
    test_mok_skins(c);
    test_ktex(c);
    test_eok(c);
    kv::mem_shutdown();
    return kv::test_report(c, "mok_tests");
}
