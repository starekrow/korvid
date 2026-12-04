// Korvid net: connect by name for code that waits (net.h, net slice 2 M4, Decided 4): the
// thread's idna, lookup and race, on the caller's thread, with no queue and no net thread.
// The answer is a NetStream: a blocking stream that holds a socket today and TLS's session
// too in slice 3, with no caller's code changed.
#include "net_internal.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"

namespace kv {

bool net_connect_now(const char* host, u16 port, NetStream* out, f64 seconds, i32* err) {
    out->close();
    if (!host || !*host) { if (err) *err = Err::Invalid; return false; }
    f64 t0 = time_now();
    f64 deadline = seconds >= 0.0 ? t0 + seconds : -1.0;
    auto left = [&]() { return deadline < 0.0 ? -1.0 : (deadline - time_now() > 0.0 ? deadline - time_now() : 0.0); };
    PathBuf ascii;
    i32 why = 0;
    if (!net_name_ascii(host, ascii, &why)) { if (err) *err = why; return false; }
    NetAddrs found;
    if (!net_lookup_now(ascii.c_str(), port, &found, left(), NetFamily::None, &why)) {
        KV_INFO("net", "connect to %s:%u: the lookup: %s", host, port, os_error_text(why));
        ascii.free();
        if (err) *err = why;
        return false;
    }
    NetRace race;
    race.begin(found, time_now(), nullptr);
    Array<NetWaitItem> items;
    u32 won = 0;
    i32 r = 0;
    for (;;) {
        f64 now = time_now();
        r = race.step(now, &won);
        if (r) break;
        if (deadline >= 0.0 && now >= deadline) break;
        items.clear();
        race.items(items);
        f64 until = race.next_time();
        if (deadline >= 0.0 && (until < 0.0 || deadline < until)) until = deadline;
        net_wait_many(items.data, items.len, nullptr, until < 0.0 ? -1.0 : (until - now > 0.0 ? until - now : 0.0));
    }
    items.free();
    if (r == 1) {
        out->sock = race.socks[won];
        race.socks[won] = NetSocket{};
        race.close_all();
        ascii.free();
        return true;
    }
    char tried[600];
    race.describe(tried, sizeof tried);
    i32 e = r == -1 ? race.last_error() : (i32)Err::TimedOut;
    KV_INFO("net", "connect to %s:%u: %s (%s; after %.2f s)", host, port, os_error_text(e), tried, time_now() - t0);
    race.close_all();
    ascii.free();
    if (err) *err = e;
    return false;
}

} // namespace kv
