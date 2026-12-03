#include "korvid/core/test.h"

void test_vec2(kv::TestCtx&);
void test_affine2(kv::TestCtx&);
void test_scalar(kv::TestCtx&);
void test_space3(kv::TestCtx&);
void test_collide3(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_vec2(c);
    test_affine2(c);
    test_scalar(c);
    test_space3(c);
    test_collide3(c);
    return kv::test_report(c, "math_tests");
}
