// Korvid http: the blocking twin (H15). The same head and the same machine as a request on
// the queue (client.cc, exchange.cc), driven from a NetStream on the caller's thread: no
// queue, no net thread, no pool, a connection a call.
#include "http_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"

namespace kv {

bool http_get_now(const char* url, IoBytes* out, f64 seconds, Allocator* alloc, i32* err) {
    *out = IoBytes{};
    if (err) *err = 0;
    f64 began = time_now();
    f64 end = began + (seconds > 0.0 ? seconds : 0.0);
    HttpUrl u;
    LocalPath shown;
    const char* why = nullptr;
    HttpStage stage = HttpStage::Url;
    i32 e = 0;
    NetStream ns;
    HttpXfer x;
    bool xfer = false;
    PathBuf head;
    auto failed = [&](HttpStage st, i32 code, const char* w) {
        KV_INFO("http", "GET %s: %s: %s (%s) after %.2f s", shown.c_str(), http_stage_name(st), w, os_error_name(code), time_now() - began);
        if (err) *err = code;
        if (xfer) http_xfer_free(x);
        ns.close();
        head.free();
        u.free();
        return false;
    };
    if (!http_url_parse(url, &u, &why)) { shown.set(url ? url : ""); return failed(HttpStage::Url, Err::Invalid, why); }
    http_url_format(u, shown, false);
    HttpHeadSpec h;
    h.url = &u;
    h.close = true;
    if (!http_write_head(h, head, &why)) return failed(HttpStage::Url, Err::Invalid, why);
    NetTls tls;
    if (!net_connect_now(u.host, u.port, &ns, end - time_now(), &e, u.tls() ? &tls : nullptr))
        return failed(http_connect_stage(e), e, e == Err::TimedOut ? "no connection in time" : "the connect failed");
    stage = HttpStage::Send;
    if (!ns.write_now(head.c_str(), head.len(), end - time_now())) {
        e = ns.error() ? ns.error() : (i32)Err::TimedOut;
        return failed(stage, e, "the request could not be sent");
    }
    HttpParseSpec ps;
    http_xfer_init(x, ps, alloc, 16u << 20);
    xfer = true;
    stage = HttpStage::Head;
    u8 buf[16 * 1024];
    f64 first = 0.0;
    i32 got = 0;
    while (!got) {
        f64 left = end - time_now();
        if (left <= 0.0) return failed(x.head_seen ? HttpStage::Body : HttpStage::Head, Err::TimedOut, "no answer in time");
        i32 n = ns.read(buf, sizeof buf, left);
        u32 cons = 0;
        if (n > 0) {
            if (first == 0.0) first = time_now();
            got = http_xfer_feed(x, buf, (u32)n, HttpEnd::No, &cons);
        } else if (n < 0) {
            i32 ce = ns.error();
            if (ce && ce != Err::TlsTruncated) return failed(x.head_seen ? HttpStage::Body : HttpStage::Head, ce, "the connection failed");
            got = http_xfer_feed(x, nullptr, 0, ce ? HttpEnd::Unclean : HttpEnd::Clean, &cons);
            if (!got) return failed(HttpStage::Body, Err::HttpTruncated, "the connection ended");
        }
    }
    if (got < 0) return failed(x.stage, x.err, x.why);
    NetConnInfo info;
    ns.conn_info(&info);
    HttpTook tk;
    tk.connect = time_now() - began;
    tk.first_byte = first > 0.0 ? first - began : 0.0;
    tk.total = time_now() - began;
    LocalPath full;
    http_url_format(u, full, true);
    *out = http_xfer_result(x, full.c_str(), &info, tk);
    if (!out->data) return failed(HttpStage::Sink, Err::NoMemory, "no memory for the response");
    http_xfer_free(x);
    ns.close();
    head.free();
    u.free();
    return true;
}

} // namespace kv
