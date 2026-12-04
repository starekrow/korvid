#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"

void test_pairs3(kv::TestCtx&);
void test_bodies3(kv::TestCtx&);
void test_static3_world(kv::TestCtx&);
void test_move3(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_pairs3(c);
    test_bodies3(c);
    test_static3_world(c);
    test_move3(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "collision3_tests");
}
