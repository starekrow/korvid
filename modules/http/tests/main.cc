// http (net slice 4): milestone 1's machine with no network (URLs, the request written, the
// response read at every split, and with KV_FUZZ_SECONDS the fuzzer; KV_HTTP_CASE runs one
// case the fuzzer wrote out with KV_HTTP_FUZZ_DUMP again), then requests on the queue: the
// client, the pool and redirects, the sinks, bodies and files, resume.
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

void test_url(kv::TestCtx&);
void test_request(kv::TestCtx&);
void test_response(kv::TestCtx&);
void test_http_fuzz(kv::TestCtx&);
void test_http_case(kv::TestCtx&);
void test_client(kv::TestCtx&);
void test_pool(kv::TestCtx&);
void test_sinks(kv::TestCtx&);
void test_resume(kv::TestCtx&);

int main() {
    kv::TestCtx c;
    test_url(c);
    test_request(c);
    test_response(c);
    test_http_fuzz(c);
    test_http_case(c);
    test_client(c);
    test_pool(c);
    test_sinks(c);
    test_resume(c);
    int rc = kv::test_report(c, "http_tests");
    kv::mem_shutdown();
    return rc;
}
