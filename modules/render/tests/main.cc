#include "korvid/core/test.h"

void test_world_apply(kv::TestCtx&);
void test_world_materials(kv::TestCtx&);
void test_world_runs(kv::TestCtx&);
void test_world_push(kv::TestCtx&);
void test_world_sort_check(kv::TestCtx&);
void test_ui_lists(kv::TestCtx&);
void test_world3(kv::TestCtx&);
void test_world3_skins(kv::TestCtx&);
void test_world3_views(kv::TestCtx&);
void test_world3_blend(kv::TestCtx&);
void test_world3_billboards(kv::TestCtx&);
void test_world3_particles(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_world_apply(c);
    test_world_materials(c);
    test_world_runs(c);
    test_world_push(c);
    test_world_sort_check(c);
    test_ui_lists(c);
    test_world3(c);
    test_world3_skins(c);
    test_world3_views(c);
    test_world3_blend(c);
    test_world3_billboards(c);
    test_world3_particles(c);
    return kv::test_report(c, "render_tests");
}
