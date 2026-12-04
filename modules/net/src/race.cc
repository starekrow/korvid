// Korvid net: connect by name's race (RFC 8305), for the thread and for the blocking twin
// (net_internal.h, net slice 2 M4). The addresses interleaved by family, IPv6 first; the
// first attempt at once, the next every 250 ms while the earlier ones are silent; one that
// fails outright starts the next at once; the first to connect wins and the rest are
// closed. Nothing here waits: whoever runs it waits on its items until next_time().
#include "net_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/os_error.h"
#include <string.h>

namespace kv {

namespace {
constexpr f64 kRaceDelay = 0.25; // RFC 8305's Connection Attempt Delay
}

void NetRace::begin(const NetAddrs& found, f64 now, const NetSeams* s) {
    *this = NetRace{};
    seams = s ? *s : NetSeams{};
    // Interleaved by family, IPv6 first, each family in the resolver's order.
    const NetAddr* v6[16];
    const NetAddr* v4[16];
    u32 n6 = 0, n4 = 0;
    for (u32 i = 0; i < found.count; ++i) {
        if (found.at[i].family == NetFamily::V6) v6[n6++] = &found.at[i];
        else v4[n4++] = &found.at[i];
    }
    for (u32 i6 = 0, i4 = 0; count < kNetRaceMost && (i6 < n6 || i4 < n4);) {
        if (i6 < n6) addrs[count++] = *v6[i6++];
        if (count < kNetRaceMost && i4 < n4) addrs[count++] = *v4[i4++];
    }
    next_at = now; // the first at once
}

void NetRace::start_next(f64 now) {
    u32 i = next++;
    next_at = now + kRaceDelay;
    state[i] = kRaceTrying;
    if (seams.attempt) {
        f64 after = 0.0;
        i32 r = seams.attempt(seams.user, addrs[i], &after);
        if (r == Err::TimedOut) { fake[i] = true; fail_at[i] = -1.0; return; }      // silent: never answers
        if (r) { fake[i] = true; fail_at[i] = now + (after > 0.0 ? after : 0.0); err[i] = r; return; }
    }
    i32 why = 0;
    if (!net_connect(addrs[i], &socks[i], &why)) { state[i] = kRaceFailed; err[i] = why ? why : (i32)Err::Io; next_at = now; }
}

i32 NetRace::step(f64 now, u32* winner) {
    for (u32 i = 0; i < next; ++i) {
        if (state[i] != kRaceTrying) continue;
        if (fake[i]) {
            if (fail_at[i] >= 0.0 && now >= fail_at[i]) { state[i] = kRaceFailed; next_at = now; }
            continue;
        }
        NetLink l = socks[i].link();
        if (l == NetLink::Up) {
            state[i] = kRaceWon;
            *winner = i;
            for (u32 k = 0; k < next; ++k) if (k != i && state[k] == kRaceTrying) { socks[k].close(); state[k] = kRaceDropped; }
            return 1;
        }
        if (l == NetLink::Failed) {
            state[i] = kRaceFailed;
            err[i] = socks[i].error ? socks[i].error : (i32)Err::Io;
            socks[i].close();
            next_at = now; // failed outright: the next at once
        }
    }
    while (next < count && now >= next_at) start_next(now);
    for (u32 i = 0; i < next; ++i) if (state[i] == kRaceTrying) return 0;
    return next < count ? 0 : -1;
}

f64 NetRace::next_time() const {
    f64 t = next < count ? next_at : -1.0;
    for (u32 i = 0; i < next; ++i)
        if (state[i] == kRaceTrying && fake[i] && fail_at[i] >= 0.0 && (t < 0.0 || fail_at[i] < t)) t = fail_at[i];
    return t;
}

void NetRace::items(Array<NetWaitItem>& out) const {
    for (u32 i = 0; i < next; ++i) {
        if (state[i] != kRaceTrying || fake[i]) continue;
        NetWaitItem it;
        it.fd = socks[i].fd;
        it.want_read = false;
        it.want_write = true;
        out.push(it);
    }
}

i32 NetRace::last_error() const {
    i32 e = 0;
    for (u32 i = 0; i < next; ++i) if (state[i] == kRaceFailed && err[i]) e = err[i];
    return e;
}

void NetRace::describe(char* out, u32 cap) const {
    u32 n = 0;
    out[0] = 0;
    for (u32 i = 0; i < count && n < cap; ++i) {
        char a[kNetAddrText];
        net_addr_format(addrs[i], a, sizeof a);
        const char* what = state[i] == kRaceFailed ? os_error_text(err[i]) : state[i] == kRaceTrying ? "no answer" : "not tried";
        n += (u32)format(out + n, cap - n, "%s%s %s", n ? ", " : "", a, what);
    }
}

void NetRace::close_all() {
    for (u32 i = 0; i < next; ++i) {
        if (os_handle_open(socks[i].fd)) socks[i].close();
        socks[i].out.free();
    }
}

} // namespace kv
