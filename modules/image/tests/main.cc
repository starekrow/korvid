#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_png(kv::TestCtx&);
void test_png_encode(kv::TestCtx&);
void test_ppm(kv::TestCtx&);
void test_jpeg(kv::TestCtx&);
void test_bmp(kv::TestCtx&);
void test_png_fuzz(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_png(c);
    test_png_encode(c);
    test_ppm(c);
    test_jpeg(c);
    test_bmp(c);
    test_png_fuzz(c);
    int rc = kv::test_report(c, "image_tests");
    kv::mem_shutdown();
    return rc;
}
