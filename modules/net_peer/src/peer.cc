// Korvid net: the scripted peer (peer.h), for tests. A listener on both loopback addresses
// and a thread that takes each connection in turn and runs the script on it with the
// platform's blocking calls, in short waits so finish() can stop it. Everything here is the
// peer's thread's until finish() has joined it.
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"
#include "korvid/platform/io.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

namespace kv {

namespace {

constexpr f64 kSlice = 0.02;

// ASCII, any case: a header's name.
bool same_name(const char* a, const char* b, u32 n) {
    for (u32 i = 0; i < n; ++i) {
        char x = a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] + 32) : a[i];
        char y = b[i] >= 'A' && b[i] <= 'Z' ? (char)(b[i] + 32) : b[i];
        if (x != y) return false;
    }
    return true;
} // the longest a blocking call waits before looking at `stop`

struct Run {
    NetPeer&   p;
    NetSocket  s;
    u64        moved = 0;   // either way, for cut_after
    bool       cut = false; // cut_after reached: the connection was ended on purpose

    bool stopping() const { return atomic_load(&p.stop, MO_RELAXED) != 0; }

    bool fail(const char* fmt, ...) KV_PRINTF(2, 3) {
        if (!p.why[0]) {
            char text[160];
            va_list args;
            va_start(args, fmt);
            vformat(text, sizeof text, fmt, args);
            va_end(args);
            format(p.why, sizeof p.why, "connection %u: %s", p.taken, text);
        }
        return false;
    }

    // The fault: past cut_after bytes moved, the connection ends here.
    bool past_cut() {
        if (!p.faults.cut_after || moved < p.faults.cut_after) return false;
        if (p.faults.reset) s.close_reset(); else s.close();
        cut = true;
        return true;
    }

    // Reads up to `cap`: bytes, 0 for none yet, -1 for the end (or a failure, in s.error).
    i32 read(u8* buf, u32 cap) {
        if (p.faults.cut_after && cap > p.faults.cut_after - moved) cap = (u32)(p.faults.cut_after - moved);
        i32 n = s.read(buf, cap, kSlice);
        if (n > 0) { moved += (u64)n; atomic_add_fetch(&p.received, (u64)n, MO_RELAXED); }
        return n;
    }

    bool send(const u8* data, u32 size) {
        while (size) {
            if (stopping()) return fail("stopped while sending");
            u32 n = size;
            if (p.faults.cut_after && n > p.faults.cut_after - moved) n = (u32)(p.faults.cut_after - moved);
            if (!s.write_now(data, n, kSlice)) {
                if (!s.is_open()) return fail("the far end went away while it sent (%s)", os_error_text(s.error));
                // The time ran out: what the kernel did not take is queued in s.out.
                u32 queued = s.pending();
                u32 took = n - (queued < n ? queued : n);
                while (s.pending()) {
                    if (stopping()) return fail("stopped while sending");
                    s.write_now(nullptr, 0, kSlice);
                    if (!s.is_open()) return fail("the far end went away while sending");
                }
                (void)took;
            }
            moved += n; atomic_add_fetch(&p.sent, (u64)n, MO_RELAXED); data += n; size -= n;
            if (past_cut()) return true;
        }
        return true;
    }

    // Both ways between `s` and a connection to `to`, the faults in the middle: cut_after
    // ends both (with a reset if asked), flip_at inverts one byte. An end is passed on as a
    // half-close, a failure as a close.
    bool relay(const NetAddr& to) {
        NetSocket up;
        i32 err = 0;
        if (!net_connect_now(to, &up, 2.0, &err)) return fail("the relay could not connect on (%s)", os_error_text(err));
        u8 buf[16384];
        bool ends[2] = {false, false}; // what came from each: s's, up's
        NetSocket* side[2] = {&s, &up};
        for (;;) {
            if (stopping()) { up.close(); return fail("stopped in a relay after %llu bytes", (unsigned long long)moved); }
            if (ends[0] && ends[1]) break;
            NetWaitItem items[2];
            items[0].fd = s.fd; items[0].want_read = !ends[0]; items[0].want_write = false; items[0].got = 0;
            items[1].fd = up.fd; items[1].want_read = !ends[1]; items[1].want_write = false; items[1].got = 0;
            net_wait_many(items, 2, nullptr, kSlice);
            for (u32 k = 0; k < 2; ++k) {
                if (ends[k]) continue;
                NetSocket& from = *side[k];
                NetSocket& into = *side[1 - k];
                u32 cap = sizeof buf;
                if (p.faults.cut_after && cap > p.faults.cut_after - moved) cap = (u32)(p.faults.cut_after - moved);
                i32 n = from.read(buf, cap);
                if (n > 0) {
                    if (p.faults.flip_at && p.faults.flip_at > moved && p.faults.flip_at <= moved + (u64)n) buf[p.faults.flip_at - 1 - moved] ^= 0xFF;
                    moved += (u64)n;
                    atomic_add_fetch(k ? &p.sent : &p.received, (u64)n, MO_RELAXED);
                    if (!into.write_now(buf, (u32)n, 5.0)) { from.close(); into.close(); return true; } // that end went away
                    if (p.faults.cut_after && moved >= p.faults.cut_after) {
                        if (p.faults.reset) { s.close_reset(); up.close_reset(); } else { s.close(); up.close(); }
                        cut = true;
                        return true;
                    }
                } else if (n < 0) {
                    ends[k] = true;
                    if (from.error) { s.close(); up.close(); return true; } // a reset: passed on as a close
                    into.shut_write(1.0);
                }
            }
        }
        up.close();
        up.out.free();
        return true;
    }

    // One byte, waiting for it: false at the end or a stop.
    bool byte(u8* b) {
        for (;;) {
            if (stopping()) return false;
            i32 n = read(b, 1);
            if (n < 0) return false;
            if (n == 1) return true;
        }
    }

    // A line to its LF, the CR before it dropped: false at the end, or past `cap`.
    bool line(char* out, u32 cap) {
        u32 n = 0;
        for (;;) {
            u8 b;
            if (!byte(&b)) return false;
            if (b == '\n') break;
            if (n + 1 >= cap) return false;
            out[n++] = (char)b;
        }
        if (n && out[n - 1] == '\r') --n;
        out[n] = 0;
        return true;
    }

    bool exact(const u8* want, u64 offset, u32 size) {
        u8 b;
        for (u32 i = 0; i < size; ++i) {
            if (!byte(&b)) return fail("the end came at byte %u of a body of %u", i, size);
            u8 w = want ? want[i] : net_peer_pattern(offset + i);
            if (b != w) return fail("body byte %u is 0x%02x, 0x%02x expected", i, b, w);
        }
        return true;
    }

    bool expect_head(const NetPeerStep& st) {
        char ln[2048];
        u32 at = 0;
        p.head[0] = 0;
        for (;;) {
            if (!line(ln, sizeof ln)) return fail("the head ended early, or a line was too long");
            if (!ln[0]) break;
            u32 k = (u32)strlen(ln);
            if (at + k + 2 < sizeof p.head) { memcpy(p.head + at, ln, k); at += k; p.head[at++] = '\n'; p.head[at] = 0; }
        }
        // Each wanted line against what came.
        const char* w = (const char*)st.data;
        bool first = true;
        while (*w) {
            const char* e = strchr(w, '\n');
            u32 k = e ? (u32)(e - w) : (u32)strlen(w);
            char want[512];
            if (k >= sizeof want) return fail("a wanted line is too long");
            memcpy(want, w, k);
            want[k] = 0;
            w += k + (e ? 1 : 0);
            if (first) {
                first = false;
                const char* nl = strchr(p.head, '\n');
                if (!nl || (u32)(nl - p.head) != k || memcmp(p.head, want, k)) return fail("the request line is not \"%s\": %.80s", want, p.head);
                continue;
            }
            bool absent = want[0] == '!';
            const char* name = absent ? want + 1 : want;
            const char* colon = strchr(name, ':');
            u32 nlen = colon ? (u32)(colon - name) : (u32)strlen(name);
            const char* value = colon ? colon + 1 : nullptr;
            while (value && *value == ' ') ++value;
            bool found = false;
            for (const char* h = strchr(p.head, '\n'); h && h[1]; h = strchr(h + 1, '\n')) {
                const char* hn = h + 1;
                const char* hc = strchr(hn, ':');
                const char* he = strchr(hn, '\n');
                if (!hc || (he && hc > he) || (u32)(hc - hn) != nlen || !same_name(hn, name, nlen)) continue;
                if (!value) { found = true; break; }
                const char* hv = hc + 1;
                while (*hv == ' ') ++hv;
                u32 vlen = (u32)((he ? he : hv + strlen(hv)) - hv);
                if (vlen == strlen(value) && !memcmp(hv, value, vlen)) { found = true; break; }
            }
            if (absent && found) return fail("the head has %.*s, which it should not", (int)nlen, name);
            if (!absent && !found) return fail("the head has no \"%s\": %.300s", want, p.head);
        }
        return true;
    }

    bool expect_body(const NetPeerStep& st) {
        const u8* want = (const u8*)st.data;
        if (st.piece != 1) return exact(want, st.offset, st.size);
        u32 got = 0;
        char ln[256];
        for (;;) {
            if (!line(ln, sizeof ln)) return fail("a chunk's size line ended early");
            char* end = nullptr;
            unsigned long n = strtoul(ln, &end, 16);
            if (end == ln) return fail("a chunk's size line is not hex: %s", ln);
            if (!n) break;
            if (got + n > st.size) return fail("the chunks hold more than %u bytes", st.size);
            if (!exact(want ? want + got : nullptr, st.offset + got, (u32)n)) return false;
            got += (u32)n;
            if (!line(ln, sizeof ln) || ln[0]) return fail("no CRLF after a chunk's data");
        }
        if (got != st.size) return fail("the chunks hold %u bytes, %u expected", got, st.size);
        for (;;) { // the trailer section, to its blank line
            if (!line(ln, sizeof ln)) return fail("the chunked body did not end");
            if (!ln[0]) return true;
        }
    }

    bool step(const NetPeerStep& st) {
        u8 buf[16384];
        switch (st.op) {
        case NetPeerOp::Expect: {
            u32 got = 0;
            while (got < st.size) {
                if (stopping()) return fail("stopped at byte %u of an expect", got);
                u32 want = st.size - got < sizeof buf ? st.size - got : (u32)sizeof buf;
                i32 n = read(buf, want);
                if (n < 0) return fail("the end came at byte %u of %u expected", got, st.size);
                if (n == 0) { if (past_cut()) return true; continue; }
                if (memcmp(buf, (const u8*)st.data + got, (u32)n) != 0) return fail("bytes %u to %u are not what was expected", got, got + (u32)n);
                got += (u32)n;
                if (past_cut()) return true;
            }
            return true;
        }
        case NetPeerOp::Send: {
            const u8* d = (const u8*)st.data;
            if (st.split && st.split < st.size) {
                if (!send(d, st.split) || cut) return !cut ? false : true;
                time_sleep(st.seconds > 0.0 ? st.seconds : 0.002); // apart, so the far end reads two pieces
                return send(d + st.split, st.size - st.split);
            }
            u32 piece = st.piece ? st.piece : st.size;
            for (u32 at = 0; at < st.size && !cut; at += piece) {
                u32 n = st.size - at < piece ? st.size - at : piece;
                if (!send(d + at, n)) return false;
                if (st.seconds > 0.0 && at + n < st.size) time_sleep(st.seconds);
            }
            return true;
        }
        case NetPeerOp::Source: {
            u32 piece = st.piece ? st.piece : (u32)sizeof buf;
            if (piece > sizeof buf) piece = sizeof buf;
            for (u64 at = 0; at < st.size && !cut;) {
                u32 n = st.size - at < piece ? (u32)(st.size - at) : piece;
                for (u32 i = 0; i < n; ++i) buf[i] = net_peer_pattern(st.offset + at + i);
                if (!send(buf, n)) return false;
                at += n;
            }
            return true;
        }
        case NetPeerOp::Sink: {
            u64 got = 0;
            for (;;) {
                if (stopping()) return fail("stopped in a sink after %llu bytes", (unsigned long long)got);
                i32 n = read(buf, sizeof buf);
                if (n < 0) break;
                if (n == 0) { if (past_cut()) return true; continue; }
                for (i32 i = 0; i < n; ++i)
                    if (buf[i] != net_peer_pattern(st.offset + got + (u64)i)) return fail("byte %llu of the pattern is wrong", (unsigned long long)(got + (u64)i));
                got += (u64)n;
                if (past_cut()) return true;
            }
            if (s.error) return fail("the sink ended with %s after %llu bytes", os_error_text(s.error), (unsigned long long)got);
            if (st.size && got != st.size) return fail("the sink had %llu bytes, %u expected", (unsigned long long)got, st.size);
            return true;
        }
        case NetPeerOp::Echo: {
            u64 got = 0;
            for (;;) {
                if (stopping()) return fail("stopped in an echo after %llu bytes", (unsigned long long)got);
                if (st.size && got >= st.size) return true;
                u32 cap = sizeof buf;
                if (st.size && st.size - got < cap) cap = (u32)(st.size - got);
                i32 n = read(buf, cap);
                if (n < 0) return true;
                if (n == 0) { if (past_cut()) return true; continue; }
                got += (u64)n;
                if (!send(buf, (u32)n)) return false;
                if (cut) return true;
            }
        }
        case NetPeerOp::Wait: {
            f64 end = time_now() + st.seconds;
            while (time_now() < end && !stopping()) time_sleep(kSlice);
            return true;
        }
        case NetPeerOp::Hold: {
            f64 end = time_now() + st.seconds;
            while (time_now() < end && !stopping()) {
                if (read(buf, sizeof buf) < 0) return true; // the far end's end, or its failure: what was held for
                if (past_cut()) return true;
            }
            return true;
        }
        case NetPeerOp::Shut:
            if (!s.shut_write(5.0)) return fail("shut_write failed (%s)", os_error_text(s.error));
            return true;
        case NetPeerOp::Close:
            s.close();
            return true;
        case NetPeerOp::Reset:
            s.close_reset();
            return true;
        case NetPeerOp::Relay: return relay(st.to);
        case NetPeerOp::ExpectHead: return expect_head(st);
        case NetPeerOp::ExpectBody: return expect_body(st);
        case NetPeerOp::ExpectEnd: {
            for (;;) {
                if (stopping()) return fail("stopped waiting for the end");
                i32 n = read(buf, sizeof buf);
                if (n < 0) return s.error ? fail("the end came as %s", os_error_text(s.error)) : true;
                if (n > 0) return fail("%d bytes came where the end was expected", n);
            }
        }
        }
        return fail("no such step");
    }
};

void peer_main(void* arg) {
    NetPeer& p = *(NetPeer*)arg;
    bool ok = true;
    if (p.faults.accept_after > 0.0) {
        f64 end = time_now() + p.faults.accept_after;
        while (time_now() < end && !atomic_load(&p.stop, MO_RELAXED)) time_sleep(0.005);
    }
    for (u32 k = 0; k < p.connections && ok; ++k) {
        Handle fd;
        while (!atomic_load(&p.stop, MO_RELAXED) && !os_handle_open(fd = p.listener.accept(kSlice))) {}
        if (!os_handle_open(fd)) { ok = false; if (!p.why[0]) format(p.why, sizeof p.why, "stopped before connection %u came", k + 1); break; }
        Run r{p, NetSocket{}};
        r.s.adopt(fd);
        ++p.taken;
        if (p.faults.never_reads) {
            while (!atomic_load(&p.stop, MO_RELAXED)) time_sleep(kSlice);
            r.s.close();
            break;
        }
        for (u32 i = 0; i < p.count && ok && !r.cut; ++i) ok = r.step(p.steps[i]);
        if (r.s.is_open() || os_handle_open(r.s.fd)) r.s.close();
        r.s.out.free();
    }
    p.ok = ok;
    atomic_store(&p.done, 1u, MO_RELEASE);
}

NetPeerStep make(NetPeerOp op, const void* data = nullptr, u32 size = 0) {
    NetPeerStep st;
    st.op = op;
    st.data = data;
    st.size = size;
    return st;
}

} // namespace

NetPeerStep peer_expect(const char* text) { return make(NetPeerOp::Expect, text, (u32)strlen(text)); }
NetPeerStep peer_send(const char* text, u32 piece, f64 apart) {
    NetPeerStep st = make(NetPeerOp::Send, text, (u32)strlen(text));
    st.piece = piece;
    st.seconds = apart;
    return st;
}
NetPeerStep peer_source(u32 size, u64 offset, u32 piece) {
    NetPeerStep st = make(NetPeerOp::Source, nullptr, size);
    st.offset = offset;
    st.piece = piece;
    return st;
}
NetPeerStep peer_sink(u32 expected) { return make(NetPeerOp::Sink, nullptr, expected); }
NetPeerStep peer_echo(u32 most) { return make(NetPeerOp::Echo, nullptr, most); }
NetPeerStep peer_wait(f64 seconds) { NetPeerStep st = make(NetPeerOp::Wait); st.seconds = seconds; return st; }
NetPeerStep peer_hold(f64 most) { NetPeerStep st = make(NetPeerOp::Hold); st.seconds = most; return st; }
NetPeerStep peer_shut() { return make(NetPeerOp::Shut); }
NetPeerStep peer_close() { return make(NetPeerOp::Close); }
NetPeerStep peer_reset() { return make(NetPeerOp::Reset); }
NetPeerStep peer_expect_end() { return make(NetPeerOp::ExpectEnd); }
NetPeerStep peer_relay(const NetAddr& to) { NetPeerStep st = make(NetPeerOp::Relay); st.to = to; return st; }
NetPeerStep peer_expect_head(const char* lines) { return make(NetPeerOp::ExpectHead, lines, (u32)strlen(lines)); }
NetPeerStep peer_expect_body(const char* text, bool chunked) {
    NetPeerStep st = make(NetPeerOp::ExpectBody, text, (u32)strlen(text));
    st.piece = chunked ? 1 : 0;
    return st;
}
NetPeerStep peer_expect_body_pattern(u32 size, u64 offset, bool chunked) {
    NetPeerStep st = make(NetPeerOp::ExpectBody, nullptr, size);
    st.offset = offset;
    st.piece = chunked ? 1 : 0;
    return st;
}

bool NetPeer::start(const NetPeerStep* script, u32 n, const NetPeerFaults& f, u32 conns) {
    if (n > KV_COUNTOF(steps) || running) return false;
    if (n) memcpy(steps, script, sizeof(NetPeerStep) * n);
    count = n;
    faults = f;
    connections = conns ? conns : 1;
    ok = false;
    why[0] = 0;
    received = sent = 0;
    taken = 0;
    atomic_store(&stop, 0u, MO_RELAXED);
    atomic_store(&done, 0u, MO_RELAXED);
    if (!listener.is_open() && !listener.open(0)) { format(why, sizeof why, "no listener"); return false; }
    running = os_thread_start(&thread, peer_main, this, "net peer");
    return running;
}

bool NetPeer::finish(f64 seconds) {
    if (!running) return false;
    f64 end = time_now() + seconds;
    while (!atomic_load(&done, MO_ACQUIRE) && time_now() < end) time_sleep(0.002);
    bool late = !atomic_load(&done, MO_ACQUIRE);
    atomic_store(&stop, 1u, MO_RELAXED);
    os_thread_join(&thread);
    running = false;
    listener.close();
    if (late && !why[0]) format(why, sizeof why, "the script had not ended after %.1f s", seconds);
    return ok && !late;
}

bool NetPeer::finish(f64 seconds, IoQueue& q) {
    if (!running) return false;
    f64 end = time_now() + seconds;
    while (!atomic_load(&done, MO_ACQUIRE) && time_now() < end) { q.pump(); time_sleep(0.0005); }
    return finish(end - time_now() > 0.0 ? end - time_now() : 0.0);
}

void NetPeer::abandon() {
    if (!running) return;
    atomic_store(&stop, 1u, MO_RELAXED);
    os_thread_join(&thread);
    running = false;
    listener.close();
}

bool net_peer_every_split(NetPeerStep* steps, u32 count, u32 at, const char* bytes,
                          bool (*run)(void* user, const NetPeerStep* steps, u32 count), void* user) {
    u32 n = (u32)strlen(bytes);
    NetPeerStep kept = steps[at];
    bool ok = true;
    for (u32 cut = 1; cut < n && ok; ++cut) {
        steps[at] = peer_send(bytes);
        steps[at].split = cut;
        ok = run(user, steps, count);
    }
    if (ok) { steps[at] = peer_send(bytes, 1, 0.001); ok = run(user, steps, count); }
    steps[at] = kept;
    return ok;
}

} // namespace kv
