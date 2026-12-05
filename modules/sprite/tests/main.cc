#include "korvid/core/test.h"

void test_sprite_world(kv::TestCtx&);
void test_extract(kv::TestCtx&);
void test_extract_still(kv::TestCtx&);
void test_camera(kv::TestCtx&);
void test_c_sprite(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_sprite_world(c);
    test_extract(c);
    test_extract_still(c);
    test_camera(c);
    test_c_sprite(c);
    return kv::test_report(c, "sprite_tests");
}
