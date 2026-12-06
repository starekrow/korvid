// Korvid net: connections on the thread (net.h, net slice 2 M3). A connection is a socket
// polled by the thread and a stream the holder reads and writes: the thread receives
// straight into the stream's inbound ring and sends straight from its outbound one. It is
// served when the last wait found its socket ready or the holder poked it (bytes into an
// empty `out`, room in a full `in`, shut_write, close), so an idle connection costs
// nothing a pass but its place in the wait.
//
// A TLS connection (net slice 3) has the backend's filter between the socket and the rings:
// the socket fills `cin`, the filter turns it into plaintext in the inbound ring and the
// outbound ring's plaintext into `cout`, and `cout` goes to the socket (tls_serve). Its
// handshake is a state of its own, after the connect and before the stream is anyone's.
#include "net_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"
#include <new>
#include <string.h>

namespace kv {

namespace {

constexpr f64 kCloseFlush = 5.0; // what is queued at a close is sent for this long at most

// The holder's thread, and it may run as the thread frees the connection (the holder's
// close races the end it causes): so it touches only the stream, which the holder's
// reference keeps, and the state, which lives until detach. The thread takes the mark.
void conn_poke(void* user, IoStream*) { net_give_work(*(NetState*)user, true); }

int conn_describe(void*, const IoStream* s, char* out, u32 cap) {
    const NetConn* c = (const NetConn*)io_stream_user(s);
    char addr[kNetAddrText], bare[kNetAddrText], tls[8] = "";
    net_addr_format(c->info.peer, addr, sizeof addr);
    net_addr_format(c->info.peer, bare, sizeof bare, false);
    if (c->info.tls_version >= 0x0301) format(tls, sizeof tls, "tls1.%u ", (unsigned)(c->info.tls_version - 0x0301));
    if (!strcmp(c->info.host, addr) || !strcmp(c->info.host, bare)) return format(out, cap, "net %s%s", tls, addr); // an address, not a name
    return format(out, cap, "net %s%s [%s]", tls, c->info.host, addr);
}

void conn_free(NetConn* c) {
    if (c->gc) { c->gc->conn = nullptr; c->gc = nullptr; }
    if (c->job) net_lookup_cancel(c->job); // its answer is dropped when it comes
    c->job = nullptr;
    c->race.close_all();
    if (c->tls) c->tls_b->end(c->tls);
    c->tls = nullptr;
    mem_free(c->cin); // cout is in the same block
    c->cin = c->cout = nullptr;
    c->ascii.free();
    c->sock.close();
    c->sock.out.free();
    c->~NetConn();
    mem_free(c);
}

void count(u64* n, u64 by) { atomic_add_fetch(n, by, MO_RELAXED); }

// A loop that stopped at its cap with work left: served again in the next pass, which comes
// at once. A plain socket's readiness would say so; what a TLS filter holds, nothing would.
void serve_again(NetState& s, NetConn& c) {
    atomic_store(&c.poked, 1u, MO_RELAXED);
    net_give_work(s, false);
}

void post(Array<NetDone>& out, Handle h, IoStatus status, i32 err, IoStream* made = nullptr, const void* owner = nullptr) {
    NetDone d{};
    d.h = h;
    d.status = status;
    d.error = err;
    d.made = made;
    d.owner = owner;
    out.push(d);
}

// A connect's end: its completion, or for a guest's connection, told to the guest. Failed,
// the guest's record lets go of the connection, which is freed by the caller.
void post_c(Array<NetDone>& out, NetConn& c, IoStatus status, i32 err) {
    if (NetGuestConn* g = c.gc) {
        if (status == IoStatus::Done) {
            g->state = 1;
            g->stream = c.stream;
            g->info = c.info;
            io_stream_hold(c.stream); // the guest is the holder
        } else {
            g->state = -1;
            g->err = err;
            g->conn = nullptr;
            c.gc = nullptr;
        }
        c.req = Handle{};
        return;
    }
    if (status == IoStatus::Done) post(out, c.req, status, err, c.stream, c.owner);
    else post(out, c.req, status, err);
    c.req = Handle{};
}

struct AddrText {
    char text[kNetAddrText];
    explicit AddrText(const NetAddr& a) { net_addr_format(a, text, sizeof text); }
};

void socket_over(NetState& s, NetConn& c);
i32  tls_start(NetConn& c, bool server);

// The connect went one way or the other, or ran out of time. True when the connection is gone.
bool settle(NetState& s, Array<NetDone>& out, NetConn& c, f64 t) {
    NetLink l = c.sock.link();
    if (l == NetLink::Connecting) {
        if (t < c.deadline) return false;
        KV_INFO("net", "connect to %s: no answer in %.1f s", AddrText(c.info.peer).text, t - c.started);
        post_c(out, c, IoStatus::Failed, Err::TimedOut);
        count(&s.stats.connects_failed, 1);
        return true;
    }
    if (l != NetLink::Up) {
        i32 err = c.sock.error ? c.sock.error : (i32)Err::Io;
        KV_INFO("net", "connect to %s: %s", AddrText(c.info.peer).text, os_error_text(err));
        post_c(out, c, IoStatus::Failed, err);
        count(&s.stats.connects_failed, 1);
        return true;
    }
    c.stream = io_stream_make(c.in_limit, c.out_limit, &kNetStreamOps, &s, &c);
    if (!c.stream) {
        post_c(out, c, IoStatus::Failed, Err::NoMemory);
        count(&s.stats.connects_failed, 1);
        return true;
    }
    if (!c.nodelay) c.sock.set_nodelay(false);
    c.info.peer = c.sock.peer;
    c.info.local = c.sock.local;
    c.info.connect_seconds = t - c.started - c.info.lookup_seconds; // the connect's own: the lookup is said apart
    count(&s.stats.conns_open, 1);
    if (c.tls_ctx) {
        // The handshake next, its session started at its first step (hs_step), on the
        // handshake thread; the stream is the holder's when it ends.
        c.state = NetConnState::Handshake;
        return false;
    }
    c.state = NetConnState::Up;
    KV_TRACE("net", "connected to %s in %.3f s", AddrText(c.info.peer).text, c.info.connect_seconds);
    // The stream goes to the holder with the completion; everything it reads of `c` is written above.
    post_c(out, c, IoStatus::Done, 0);
    s.wake_loop = true;
    return false;
}

// The socket is done with: closed, the connection Over until the holder closes its handle.
void socket_over(NetState& s, NetConn& c) {
    c.sock.close();
    c.state = NetConnState::Over;
    count(&s.stats.conns_open, (u64)-1);
}

// The connection's end by `err`. In order (TLS's errors): the holder reads what came before it first.
void fail(NetState& s, NetConn& c, i32 err, bool in_order = false) {
    KV_INFO("net", "connection to %s: %s", AddrText(c.info.peer).text, os_error_text(err));
    if (in_order) io_stream_fail_in_order(c.stream, err);
    else io_stream_fail(c.stream, err);
    s.wake_loop = true;
    socket_over(s, c);
}

// ---- TLS: the filter between the socket and the rings -------------------------------------

// The filter's, not the socket's: what came before it is good and the holder reads it first.
bool tls_error(i32 err) { return err >= Err::NoTls && err <= Err::TlsTruncated; }

// The session on a connection whose socket is up: its buffers, then the backend's begin.
// 0, or the error.
i32 tls_start(NetConn& c, bool server) {
    c.cin = (u8*)mem_alloc(2 * kNetTlsBuf);
    if (!c.cin) return Err::NoMemory;
    c.cout = c.cin + kNetTlsBuf;
    const char* name = nullptr;
    if (!server) {
        if (c.tls_conf && c.tls_conf->server_name) name = c.tls_conf->server_name;
        else if (c.ascii.len()) name = c.ascii.c_str(); // by name; an address sends none
    }
    i32 err = 0;
    c.tls = c.tls_b->begin(c.tls_ctx, name, c.info.peer, server, &err);
    if (!c.tls) return err ? err : (i32)Err::NoTls;
    if (name) format(c.info.server_name, sizeof c.info.server_name, "%s", name);
    return 0;
}

// ---- A backend that owns the connection (net slice 5, tls_backend.h) -----------------------

// The session's wake, on the backend's thread: another step for this connection. Never after
// the session's end, which conn_free calls before the connection is freed.
void owned_wake(void* user) {
    NetConn* c = (NetConn*)user;
    atomic_store(&c->poked, 1u, MO_RELAXED);
    net_give_work(*c->net, false);
}

// A client's session to `to`, its handshake started at its first step; the stream made now,
// as a socket's is once its connect is up. 0, or the error.
i32 owned_open(NetState& s, NetConn& c, const NetAddr& to) {
    if (c.tls) { c.tls_b->end(c.tls); c.tls = nullptr; } // the address before it, which could not be reached
    const char* name = nullptr;
    if (c.tls_conf && c.tls_conf->server_name) name = c.tls_conf->server_name;
    else if (c.ascii.len()) name = c.ascii.c_str(); // by name; an address sends none
    i32 err = 0;
    c.info.peer = to;
    c.tls = c.tls_b->open(c.tls_ctx, name, to, c.nodelay, NetTlsWake{owned_wake, &c}, &err);
    if (!c.tls) return err ? err : (i32)Err::NoTls;
    if (name) format(c.info.server_name, sizeof c.info.server_name, "%s", name);
    if (!c.stream) {
        c.stream = io_stream_make(c.in_limit, c.out_limit, &kNetStreamOps, &s, &c);
        if (!c.stream) return Err::NoMemory;
        count(&s.stats.conns_open, 1);
    }
    c.info.connect_seconds = 0.0; // the backend's connect and its handshake are one: handshake_seconds holds both
    c.state = NetConnState::Handshake;
    serve_again(s, c); // its first step starts it
    return 0;
}

// The next of the race's addresses, for a connection the backend owns: tried one at a time,
// not raced. True when none is left and the connection is gone (its connect failed).
bool owned_next(NetState& s, Array<NetDone>& out, NetConn& c, f64 t, i32 last_err) {
    while (c.race.next < c.race.count) {
        i32 err = owned_open(s, c, c.race.addrs[c.race.next++]);
        if (!err) return false;
        last_err = err;
        if (err == Err::NoMemory || tls_error(err)) break;
    }
    KV_INFO("net", "connect to %s:%u: %s (after %.2f s)", c.info.host[0] ? c.info.host : AddrText(c.info.peer).text, c.port,
            os_error_text(last_err), t - c.started);
    post_c(out, c, IoStatus::Failed, last_err);
    count(&s.stats.connects_failed, 1);
    if (c.stream) {
        socket_over(s, c);
        io_stream_release(c.stream);
        c.stream = nullptr;
    }
    return true;
}

// The socket, the filter and both rings, until nothing moves: the handshake, then records
// each way, this end's close once the holder has said its end, and the socket's shut after
// it. 0, or the error that ends the connection.
i32 tls_serve_on(NetState& s, NetConn& c, bool closing, bool* wake, bool* again) {
    c.paused = false;
    c.want_write = false;
    const u32 said = io_stream_holder(c.stream);
    const bool shutting = closing || (said & kIoStreamShut);
    u32 round = 0;
    for (; round < 256; ++round) {
        bool moved = false;
        // The socket's bytes into `cin`. Not once the stream has ended, or is closing.
        if (!c.owned && !c.sock_end && !c.in_end && !closing && c.cin_len < kNetTlsBuf) {
            i32 n = c.sock.read(c.cin + c.cin_len, kNetTlsBuf - c.cin_len);
            if (n > 0) { c.cin_len += (u32)n; count(&s.stats.bytes_in, (u64)n); moved = true; }
            else if (n < 0) {
                if (c.sock.error) return c.sock.error;
                c.sock_end = true;
                moved = true;
            }
        }
        // The filter.
        NetTlsIo io;
        io.cin = c.cin;
        io.cin_len = c.cin_len;
        io.cout = c.owned ? nullptr : c.cout + c.cout_len;
        io.cout_cap = c.owned ? 0 : kNetTlsBuf - c.cout_len; // a backend that owns the connection sends its own
        if (!c.in_end && !closing) {
            io.pin_cap = io_stream_in_span(c.stream, &io.pin);
            if (!io.pin_cap && !io_stream_in_full(c.stream)) io.pin_cap = io_stream_in_span(c.stream, &io.pin);
        }
        if (c.tls_up) io.pout_len = io_stream_out_peek(c.stream, &io.pout);
        io.sock_end = c.sock_end;
        io.shut = c.tls_up && shutting && !c.tls_shut_sent && io.pout_len == 0;
        u32 flags = 0;
        count(&s.stats.tls_steps, 1);
        if (s.threaded && !net_on_thread()) count(&s.stats.tls_steps_elsewhere, 1); // M1: never, with the thread
        i32 err = c.tls_b->step(c.tls, io, &flags);
        if (io.cin_used) {
            memmove(c.cin, c.cin + io.cin_used, c.cin_len - io.cin_used);
            c.cin_len -= io.cin_used;
            moved = true;
        }
        if (io.cout_made) { c.cout_len += io.cout_made; moved = true; }
        if (io.pin_made) {
            bool first = false;
            io_stream_in_commit(c.stream, io.pin_made, &first);
            if (first) *wake = true; // a holder that had nothing is told once, not a record
            moved = true;
        }
        if (io.pout_used) { io_stream_out_consume(c.stream, io.pout_used); moved = true; }
        // Nothing to send: said so, so the holder's next write pokes (and look again if bytes came meanwhile).
        else if (c.tls_up && !io.pout_len && !shutting && !io_stream_out_idle(c.stream)) moved = true;
        if ((flags & kNetTlsUp) && !c.tls_up) { c.tls_up = true; moved = true; }
        if ((flags & kNetTlsShutSent) && !c.tls_shut_sent) { c.tls_shut_sent = true; moved = true; }
        if ((flags & kNetTlsPeerEnd) && !c.in_end) {
            c.in_end = true; // the holder reads -1 once it has the rest
            io_stream_end(c.stream);
            *wake = true;
            moved = true;
        }
        // `cout` to the socket, an alert before an error included.
        if (c.cout_len) {
            i32 sent = c.sock.send_some(c.cout, c.cout_len);
            if (sent > 0) {
                memmove(c.cout, c.cout + sent, c.cout_len - (u32)sent);
                c.cout_len -= (u32)sent;
                count(&s.stats.bytes_out, (u64)sent);
                moved = true;
            } else if (sent == 0) c.want_write = true; // the kernel's buffer is full: the wait says when
            else if (!err) return c.sock.error ? c.sock.error : (i32)Err::Reset;
        }
        if (err) return err;
        // This end's end on the socket, once TLS's close has gone (a close shuts nothing: it closes).
        if (c.tls_shut_sent && !c.cout_len && !c.shut_sent && !closing && (said & kIoStreamShut)) {
            if (!c.owned && !c.sock.shut_write(0.0)) return c.sock.error ? c.sock.error : (i32)Err::Io; // an owner shuts with its close
            c.shut_sent = true;
            moved = true;
        }
        if (!moved) break;
    }
    if (round == 256) *again = true;
    c.paused = c.cin_len == kNetTlsBuf; // the filter takes no more until the holder makes room
    return 0;
}

// On the net thread: its pass's wake, and another pass when a loop stopped at its cap.
i32 tls_serve(NetState& s, NetConn& c, bool closing) {
    bool again = false;
    i32 err = tls_serve_on(s, c, closing, &s.wake_loop, &again);
    if (again) serve_again(s, c);
    return err;
}

// What has arrived, into the holder's queue until it is full. False if the connection failed.
bool receive(NetState& s, NetConn& c) {
    c.paused = false;
    while (!c.in_end) {
        u8* p;
        u32 room = io_stream_in_span(c.stream, &p);
        if (!room) {
            if (io_stream_in_full(c.stream)) { c.paused = true; return true; } // the holder's read pokes
            continue;
        }
        i32 n = c.sock.read(p, room);
        if (n > 0) {
            bool first = false;
            io_stream_in_commit(c.stream, (u32)n, &first);
            count(&s.stats.bytes_in, (u64)n);
            if (first) s.wake_loop = true; // a holder that had nothing is told once, not a segment
            continue;
        }
        if (n == 0) return true;
        if (c.sock.error) { fail(s, c, c.sock.error); return false; }
        c.in_end = true; // the far end's end, in order: the holder reads -1 once it has the rest
        io_stream_end(c.stream);
        s.wake_loop = true;
    }
    return true;
}

// What the holder wrote, to the kernel until it takes no more; then this end's end if the
// holder said it. False if the connection failed.
bool send(NetState& s, NetConn& c, bool closing) {
    c.want_write = false;
    for (;;) {
        const u8* p;
        u32 n = io_stream_out_peek(c.stream, &p);
        if (!n) {
            if (closing) return true;
            u32 said = io_stream_holder(c.stream);
            if ((said & kIoStreamShut) && !c.shut_sent) {
                if (!c.sock.shut_write(0.0)) { fail(s, c, c.sock.error ? c.sock.error : (i32)Err::Io); return false; }
                c.shut_sent = true;
                return true;
            }
            if (c.shut_sent || io_stream_out_idle(c.stream)) return true; // the holder's next write pokes
            continue;
        }
        i32 sent = c.sock.send_some(p, n);
        if (sent > 0) {
            io_stream_out_consume(c.stream, (u32)sent);
            count(&s.stats.bytes_out, (u64)sent);
            continue;
        }
        if (sent == 0) { c.want_write = true; return true; } // the kernel's buffer is full: the wait says when
        fail(s, c, c.sock.error ? c.sock.error : (i32)Err::Reset);
        return false;
    }
}

// What the holder wrote, out: through the filter for TLS. False if the connection failed.
bool push_out(NetState& s, NetConn& c, bool closing) {
    if (!c.tls) return send(s, c, closing);
    i32 err = tls_serve(s, c, closing);
    if (err) { fail(s, c, err, tls_error(err)); return false; }
    return true;
}

// The connect by name failed: one log line with every address and what it said.
bool race_failed(NetState& s, Array<NetDone>& out, NetConn& c, i32 err, f64 t) {
    char tried[600];
    c.race.describe(tried, sizeof tried);
    KV_INFO("net", "connect to %s:%u: %s (%s; after %.2f s)", c.info.host, c.port, os_error_text(err), tried, t - c.started);
    post_c(out, c, IoStatus::Failed, err);
    count(&s.stats.connects_failed, 1);
    return true;
}

// By name: the lookup's answer, then the race. True when the connection is gone; the
// state moves to Connecting with the winner's socket, which settle() takes from there.
bool resolve_and_race(NetState& s, Array<NetDone>& out, NetConn& c, f64 t, const NetSeams& seams) {
    if (c.state == NetConnState::Resolving) {
        NetAddrs found;
        i32 err = 0;
        bool answered = false;
        if (c.seam_lookup) {
            if (t >= c.seam_ready) { answered = true; found = c.seam_out; err = c.seam_err; }
        } else if (net_lookup_take(c.job, &found, &err)) { c.job = nullptr; answered = true; }
        if (!answered) {
            if (t < c.deadline) return false;
            KV_INFO("net", "connect to %s:%u: the lookup had no answer in %.1f s", c.info.host, c.port, t - c.started);
            post_c(out, c, IoStatus::Failed, Err::TimedOut);
            count(&s.stats.connects_failed, 1);
            return true;
        }
        c.info.lookup_seconds = t - c.started;
        if (err) {
            KV_INFO("net", "connect to %s:%u: the lookup: %s", c.info.host, c.port, os_error_text(err));
            post_c(out, c, IoStatus::Failed, err);
            count(&s.stats.connects_failed, 1);
            return true;
        }
        if (!net_deny_filter(found, c.deny, c.info.host, c.port)) {
            post_c(out, c, IoStatus::Failed, Err::Denied);
            count(&s.stats.connects_failed, 1);
            return true;
        }
        c.race.begin(found, t, &seams);
        if (c.owned) return owned_next(s, out, c, t, Err::Io); // the backend connects: no race of net's
        c.state = NetConnState::Racing;
    }
    u32 won = 0;
    i32 r = c.race.step(t, &won);
    if (r == 0) {
        if (t < c.deadline) return false;
        return race_failed(s, out, c, Err::TimedOut, t);
    }
    if (r < 0) return race_failed(s, out, c, c.race.last_error() ? c.race.last_error() : (i32)Err::Io, t);
    c.sock = c.race.socks[won];
    c.race.socks[won] = NetSocket{};
    c.race.close_all();
    c.state = NetConnState::Connecting; // up already: settle() makes the stream
    return false;
}

// A splice over: the holder's read and write its own again, the request complete.
void splice_end(Array<NetDone>& out, NetConn& from, IoStatus status, i32 err) {
    NetConn& to = *from.splice_to;
    io_stream_splice_end(from.stream, to.stream);
    NetDone d{};
    d.h = from.splice_req;
    d.status = status;
    d.error = err;
    d.written = from.spliced;
    out.push(d);
    to.splice_from = nullptr;
    from.splice_to = nullptr;
    from.splice_req = Handle{};
    from.spliced = 0;
}

bool push_out(NetState& s, NetConn& c, bool closing);

// What `from` holds unread, into `to`'s queue and out; again while it moves. Ends the splice
// at `from`'s end (shutting `to` with shut_after), at a failure of either, or at either's close.
void splice_run(NetState& s, Array<NetDone>& out, NetConn& from) {
    NetConn& to = *from.splice_to;
    // Again while either side moves: a move that found `to` full is followed by a send that
    // may empty it, and then there is room for the next move. `from` is read once a pass, a
    // queue's worth: a pass stays short for the other connections (net slice 3, M1's Status).
    //
    // With TLS, sending `to`'s bytes also reads and decrypts what has come in on `to`
    // (tls_serve is both ways). When `to` is a splice's source too (`from` itself, an echo,
    // or the other half of a relay), that plaintext lands in a source's queue that nothing
    // will look at again: its socket's readiness is spent. So a queue grown by the send is
    // progress: the loop goes on for `from`, and `to` gets another pass for its own.
    u64 moved_all = 0;
    for (u32 round = 0; round < 64; ++round) {
        u32 moved = io_stream_splice_move(from.stream, to.stream);
        from.spliced += moved;
        moved_all += moved;
        if (moved) from.paused = false; // room again in `from`'s queue: read on
        u32 queued = io_stream_out_queued(to.stream);
        u32 to_in = to.tls && to.splice_to ? io_stream_in_queued(to.stream) : 0;
        if (to.state == NetConnState::Up && !push_out(s, to, false)) break;
        bool sent = io_stream_out_queued(to.stream) < queued;
        bool grew = to.tls && to.splice_to && io_stream_in_queued(to.stream) > to_in;
        if (grew && &to != &from) serve_again(s, to); // the other splice moves it in its own run
        if (!moved && !sent && !(grew && &to == &from)) break;
    }
    // A plain `from` with more to read is readable, and the wait says so. A TLS one may hold
    // it in `cin` or its filter, which nothing announces: another pass, at once.
    if (moved_all && from.tls && from.state == NetConnState::Up) serve_again(s, from);
    u32 said_from = io_stream_holder(from.stream), said_to = io_stream_holder(to.stream);
    if ((said_from | said_to) & kIoStreamClosed) { splice_end(out, from, IoStatus::Cancelled, Err::Cancelled); s.wake_loop = true; return; }
    if (to.state != NetConnState::Up && !to.shut_sent) { splice_end(out, from, IoStatus::Failed, Err::Reset); s.wake_loop = true; return; }
    bool drained = io_stream_in_queued(from.stream) == 0; // asked, not moved: a move here would leave bytes unsent
    if (from.in_end && drained) {
        if (from.shut_after) { io_stream_backend_shut(to.stream); if (to.state == NetConnState::Up) push_out(s, to, false); }
        splice_end(out, from, IoStatus::Done, 0);
        s.wake_loop = true;
    } else if (from.state == NetConnState::Over && !from.in_end) {
        splice_end(out, from, IoStatus::Failed, Err::Reset);
        s.wake_loop = true;
    }
}

// The handshake moved on, on whichever thread has the connection (the handshake thread's, or
// the net thread's without one): nothing posted, nothing of the net thread's touched. 0
// still under way; 1 up (`hs_err` an error in the same step, the stream's); -1 failed
// (`hs_err` why). `wake`: the net thread's to pass on, if it is its own step.
i32 hs_step(NetState& s, NetConn& c, f64 t, bool* wake, bool* again) {
    c.hs_at = t;
    if (!c.tls) { // the first step: the session and its buffers, off the net thread
        if (i32 err = tls_start(c, c.tls_server)) { c.hs_err = err; return -1; }
    }
    i32 err = tls_serve_on(s, c, false, wake, again);
    if (c.tls_up) {
        c.info.handshake_seconds = t - c.started - c.info.lookup_seconds - c.info.connect_seconds;
        if (c.tls_b->info) c.tls_b->info(c.tls, &c.info);
        c.hs_err = err;
        return 1;
    }
    if (!err && !c.sock_end && t < c.deadline) return 0;
    c.hs_err = err ? err : c.sock_end ? (i32)Err::TlsProtocol : (i32)Err::TimedOut;
    return -1;
}

// On the net thread: what a handshake came to. Up, the stream is the holder's: the
// connect's completion, or an arrival on the listener's owner's list. Failed, a client's
// connect fails, an accepted one is counted and closed. True when the connection is gone.
bool hs_finish(NetState& s, Array<NetDone>& out, NetConn& c, i32 r) {
    if (r > 0) {
        c.state = NetConnState::Up;
        count(&s.stats.handshakes, 1);
        u64 ns = (u64)(c.info.handshake_seconds * 1e9);
        count(&s.stats.handshake_ns, ns);
        net_max(&s.stats.handshake_longest_ns, ns);
        KV_TRACE("net", "TLS with %s in %.3f s", AddrText(c.info.peer).text, c.info.handshake_seconds);
        if (NetListen* l = c.hs_listener) {
            c.hs_listener = nullptr;
            atomic_sub_fetch(&l->handshaking, 1u, MO_RELAXED);
            net_listen_arrival(s, out, l, &c);
        } else {
            post_c(out, c, IoStatus::Done, 0); // everything it reads of `c` is written above
        }
        s.wake_loop = true;
        if (c.hs_err) fail(s, c, c.hs_err, tls_error(c.hs_err));
        // The step that ended the handshake may have brought plaintext, or the end: the
        // holder's now, and served from the next pass as any connection is.
        return false;
    }
    i32 err = c.hs_err;
    const char* why = err == Err::TimedOut ? "no answer in time" : os_error_text(err);
    count(&s.stats.handshakes_failed, 1);
    if (NetListen* l = c.hs_listener) {
        KV_INFO("net", "accepted %s: TLS handshake: %s (after %.2f s)", AddrText(c.info.peer).text, why, c.hs_at - c.started);
        atomic_sub_fetch(&l->handshaking, 1u, MO_RELAXED);
        atomic_add_fetch(&l->handshakes_failed, (u64)1, MO_RELAXED);
        c.hs_listener = nullptr;
    } else {
        KV_INFO("net", "connect to %s: TLS handshake: %s (after %.2f s)", c.info.host[0] ? c.info.host : AddrText(c.info.peer).text, why, c.hs_at - c.started);
        post_c(out, c, IoStatus::Failed, err);
        count(&s.stats.connects_failed, 1);
    }
    socket_over(s, c);
    io_stream_release(c.stream);
    return true;
}

// The handshake on the net thread: Inline, or a handshake thread that would not start.
bool handshake(NetState& s, Array<NetDone>& out, NetConn& c, f64 t) {
    bool again = false;
    i32 r = hs_step(s, c, t, &s.wake_loop, &again);
    if (again) serve_again(s, c);
    // A backend's own connection that could not be made (refused, unreachable): the next
    // address, while there is one and time for it.
    if (r < 0 && c.owned && !c.hs_listener && !tls_error(c.hs_err) && c.hs_err != Err::TimedOut && c.race.next < c.race.count &&
        t < c.deadline) {
        KV_INFO("net", "connect to %s: %s; the next address", AddrText(c.info.peer).text, os_error_text(c.hs_err));
        c.hs_err = 0;
        return owned_next(s, out, c, t, Err::Io);
    }
    return r && hs_finish(s, out, c, r);
}

// Whether handshakes go to their own thread: the net thread runs, and that one would start.
bool hs_threaded(const NetState& s) { return s.threaded && !s.hs_failed; }

// One connection served. True when it is gone (and freed by the caller).
bool serve(NetState& s, Array<NetDone>& out, NetConn& c, f64 t, const NetSeams& seams) {
    if (c.state == NetConnState::Resolving || c.state == NetConnState::Racing) {
        if (resolve_and_race(s, out, c, t, seams)) return true;
        if (c.state != NetConnState::Connecting) return false;
    }
    if (c.state == NetConnState::Connecting) {
        if (!settle(s, out, c, t)) {
            if (c.state == NetConnState::Connecting) return false;
        } else return true;
    }
    // The net thread's pass hands a socket's to the handshake thread; a backend's own has no
    // socket to wait on there, and stays (its steps wait on nothing).
    if (c.state == NetConnState::Handshake) return hs_threaded(s) && !c.owned ? false : handshake(s, out, c, t);
    u32 said = io_stream_holder(c.stream);
    bool closing = (said & kIoStreamClosed) != 0;
    if (c.state == NetConnState::Over) {
        if (c.splice_to || c.splice_from) {
            NetConn& from = c.splice_to ? c : *c.splice_from;
            splice_run(s, out, from); // ends it, at a close or this connection's end
        }
        if (!closing) return false;
        if (c.splice_to) splice_end(out, c, IoStatus::Cancelled, Err::Cancelled);
        if (c.splice_from) splice_end(out, *c.splice_from, IoStatus::Cancelled, Err::Cancelled);
        io_stream_release(c.stream);
        return true;
    }
    io_stream_tend(c.stream); // what the queues' growth left freed; an offer for `out` while it is written
    if (closing && c.close_by == 0.0) c.close_by = t + kCloseFlush;
    bool ok;
    if (c.tls) ok = push_out(s, c, closing); // both ways, through the filter
    else {
        ok = closing || receive(s, c);
        if (ok && c.state == NetConnState::Up) ok = send(s, c, closing);
    }
    // A splice from here, or into here: the bytes moved on, and its end looked for.
    if (c.splice_to) splice_run(s, out, c);
    if (c.splice_from) splice_run(s, out, *c.splice_from);
    if (!ok) return false;
    if (closing) {
        // What was queued goes first, for kCloseFlush at most (with TLS's close after it);
        // then the socket and the stream.
        bool pending = io_stream_out_queued(c.stream) || (c.tls && (c.cout_len || !c.tls_shut_sent));
        if (pending && t < c.close_by) return false;
        if (io_stream_out_queued(c.stream))
            KV_INFO("net", "connection to %s: closed with %u bytes unsent after %.0f s", AddrText(c.info.peer).text, io_stream_out_queued(c.stream), kCloseFlush);
        KV_TRACE("net", "connection to %s closed", AddrText(c.info.peer).text);
        socket_over(s, c);
        io_stream_release(c.stream);
        return true;
    }
    // Both ends have said theirs: the socket is over, the stream stays the holder's.
    if (c.in_end && c.shut_sent) socket_over(s, c);
    return false;
}

void unlist(Array<NetConn*>& a, u32 i) { a[i] = a.last(); a.pop(); }

// ---- The handshake thread (Decided 9) ------------------------------------------------------

// Something for the handshake thread: a wake only if it sleeps, as the net thread's own.
void hs_poke(NetState& s) {
    atomic_add_fetch(&s.hs_work, 1u, MO_SEQ_CST);
    if (atomic_exchange(&s.hs_sleeping, 0u, MO_SEQ_CST)) s.hs_waker.wake();
}

void hs_main(void* arg) {
    NetState& s = *(NetState*)arg;
    net_mark_thread();
    io_warn_blocking_on_thread("net handshakes"); // one slow call here stalls every handshake
    for (;;) {
        f64 t0 = time_now();
        atomic_exchange(&s.hs_work, 0u, MO_SEQ_CST);
        os_mutex_lock(&s.hs_lock);
        for (NetConn* c : s.hs_inbox) s.hs_conns.push(c);
        s.hs_inbox.clear();
        bool stop = s.hs_stop;
        os_mutex_unlock(&s.hs_lock);
        if (stop) break;
        // Each handshake moved on; those that ended, or were given up on, go back.
        bool more = false;
        for (u32 i = 0; i < s.hs_conns.len;) {
            NetConn* c = s.hs_conns[i];
            i32 r = 0;
            if (!atomic_load(&c->abandon, MO_ACQUIRE)) {
                bool wake = false, again = false;
                r = hs_step(s, *c, time_now(), &wake, &again);
                if (again) more = true;
                if (!r) { ++i; continue; }
            }
            c->hs_result = r; // 0 with `abandon`: the net thread frees it
            s.hs_back.push(c);
            unlist(s.hs_conns, i);
        }
        if (s.hs_back.len) {
            os_mutex_lock(&s.hs_lock);
            for (NetConn* c : s.hs_back) s.hs_outbox.push(c);
            atomic_store(&s.hs_outbox_count, s.hs_outbox.len, MO_RELEASE);
            os_mutex_unlock(&s.hs_lock);
            s.hs_back.clear();
            net_give_work(s, false); // the net thread completes them
        }
        f64 t1 = time_now();
        count(&s.stats.hs_passes, 1);
        count(&s.stats.hs_busy_ns, (u64)((t1 - t0) * 1e9));
        net_max(&s.stats.hs_longest_ns, (u64)((t1 - t0) * 1e9));
        if (more) continue;
        // Asleep on its sockets, its waker and the nearest deadline: said first, then one
        // more look for work given meanwhile.
        s.hs_items.clear();
        f64 until = -1.0;
        for (NetConn* c : s.hs_conns) {
            NetWaitItem it;
            it.fd = c->sock.fd;
            it.want_read = !c->sock_end && c->cin_len < kNetTlsBuf;
            it.want_write = c->want_write;
            s.hs_items.push(it);
            if (until < 0.0 || c->deadline < until) until = c->deadline;
        }
        atomic_store(&s.hs_sleeping, 1u, MO_SEQ_CST);
        if (atomic_load(&s.hs_work, MO_SEQ_CST)) { atomic_store(&s.hs_sleeping, 0u, MO_SEQ_CST); continue; }
        f64 seconds = until < 0.0 ? -1.0 : until - time_now();
        if (until >= 0.0 && seconds < 0.0) seconds = 0.0;
        io_blocking_meant(true);
        net_wait_many(s.hs_items.data, s.hs_items.len, &s.hs_waker, seconds);
        io_blocking_meant(false);
        atomic_store(&s.hs_sleeping, 0u, MO_SEQ_CST);
    }
}

// A connection whose socket is up and whose handshake is to run, into the handshake
// thread's hands; that thread started at the first. False: it would not start, and every
// handshake stays on the net thread from now on.
bool hs_give(NetState& s, NetConn* c) {
    if (!s.hs_started) {
        i32 err = 0;
        s.hs_waker.shares_sockets = true; // the net thread waits on each before and after (Windows: one port a socket)
        if (!s.hs_waker.open(&err) || !os_thread_start(&s.hs_thread, hs_main, &s)) {
            KV_WARN("net", "the handshake thread would not start (%s): handshakes run on the net thread", os_error_text(err ? err : (i32)Err::Io));
            s.hs_waker.close();
            s.hs_failed = true;
            return false;
        }
        s.hs_started = true;
    }
    s.handshaking.push(c);
    os_mutex_lock(&s.hs_lock);
    s.hs_inbox.push(c);
    os_mutex_unlock(&s.hs_lock);
    hs_poke(s);
    return true;
}

// Given up on while in the handshake thread's hands: it comes back, and is freed then.
void hs_abandon(NetState& s, NetConn* c) {
    atomic_store(&c->abandon, 1u, MO_RELEASE);
    hs_poke(s);
}

} // namespace

void net_hs_collect(NetState& s, Array<NetDone>& out) {
    if (!atomic_load(&s.hs_outbox_count, MO_ACQUIRE)) return;
    os_mutex_lock(&s.hs_lock);
    Array<NetConn*> back;
    back.alloc = s.storage;
    for (NetConn* c : s.hs_outbox) back.push(c);
    s.hs_outbox.clear();
    atomic_store(&s.hs_outbox_count, 0u, MO_RELAXED);
    os_mutex_unlock(&s.hs_lock);
    for (NetConn* c : back) {
        for (u32 i = 0; i < s.handshaking.len; ++i) if (s.handshaking[i] == c) { unlist(s.handshaking, i); break; }
        if (atomic_load(&c->abandon, MO_ACQUIRE)) { // a cancel (completed then) or its listener's close
            socket_over(s, *c);
            io_stream_release(c->stream);
            conn_free(c);
            continue;
        }
        if (hs_finish(s, out, *c, c->hs_result)) { conn_free(c); continue; }
        c->ready = kNetReadable | kNetWritable; // served this pass: what came with the handshake's end
        s.conns.push(c);
    }
    back.free();
}

void net_hs_stop(NetState& s) {
    if (s.hs_started) {
        os_mutex_lock(&s.hs_lock);
        s.hs_stop = true;
        os_mutex_unlock(&s.hs_lock);
        atomic_add_fetch(&s.hs_work, 1u, MO_SEQ_CST);
        s.hs_waker.wake();
        os_thread_join(&s.hs_thread);
        s.hs_waker.close();
        s.hs_started = false;
    }
    // Joined: whatever it held, in any of its lists, is in `handshaking` too.
    for (NetConn* c : s.handshaking) {
        io_stream_release(c->stream);
        count(&s.stats.conns_open, (u64)-1);
        conn_free(c);
    }
    s.handshaking.free();
    s.hs_inbox.free();
    s.hs_outbox.free();
    s.hs_conns.free();
    s.hs_items.free();
    s.hs_back.free();
    atomic_store(&s.hs_outbox_count, 0u, MO_RELAXED);
}

const IoStreamOps kNetStreamOps = {conn_poke, conn_describe, net_splice_op};

void net_conn_begin(NetState& s, Array<NetDone>& out, Handle h, const NetConnectCmd& cmd, const void* owner, const NetSeams& seams,
                    NetGuestConn* gc) {
    count(&s.stats.connects, 1);
    NetConn* c = mem_new<NetConn>();
    if (!c) {
        KV_ERROR("net", "connect to %s: no memory for the connection", cmd.host);
        net_tls_config_free(cmd.tls); // the thread's to take: nobody else will
        if (gc) { gc->state = -1; gc->err = Err::NoMemory; gc->conn = nullptr; }
        else post(out, h, IoStatus::Failed, Err::NoMemory);
        count(&s.stats.connects_failed, 1);
        return;
    }
    c->net = &s;
    c->req = h;
    c->gc = gc;
    if (gc) gc->conn = c;
    c->owner = owner;
    c->started = time_now();
    c->deadline = cmd.deadline;
    c->in_limit = cmd.in_limit;
    c->out_limit = cmd.out_limit;
    c->nodelay = cmd.nodelay;
    c->deny = cmd.deny;
    c->info.peer = cmd.to;
    c->port = cmd.port;
    format(c->info.host, sizeof c->info.host, "%s", cmd.host);
    i32 err = 0;
    if (cmd.tls) {
        char what[300];
        format(what, sizeof what, "connect to %s", cmd.host);
        c->tls_ctx = net_tls_context(s, cmd.tls, &c->tls_conf, &c->tls_b, what, &err);
        if (!c->tls_ctx) {
            post_c(out, *c, IoStatus::Failed, err);
            count(&s.stats.connects_failed, 1);
            conn_free(c);
            return;
        }
        c->owned = c->tls_b->owns;
    }
    if (cmd.to.family == NetFamily::None) {
        // A name: made ASCII, then looked up (the test's seam, or the platform's helper).
        if (!net_name_ascii(cmd.host, c->ascii, &err)) {
            post_c(out, *c, IoStatus::Failed, err);
            count(&s.stats.connects_failed, 1);
            conn_free(c);
            return;
        }
        c->state = NetConnState::Resolving;
        if (seams.answer && !net_is_localhost(c->ascii.c_str())) {
            f64 after = 0.0;
            c->seam_lookup = true;
            c->seam_err = seams.answer(seams.user, c->ascii.c_str(), c->port, NetFamily::None, &c->seam_out, &after);
            c->seam_ready = c->started + (after > 0.0 ? after : 0.0);
        } else if (!(c->job = net_lookup_start(c->ascii.c_str(), c->port, NetFamily::None, net_lookup_answered, &s, &err))) {
            KV_INFO("net", "connect to %s:%u: the lookup: %s", cmd.host, c->port, os_error_text(err ? err : (i32)Err::Io));
            post_c(out, *c, IoStatus::Failed, err ? err : (i32)Err::Io);
            count(&s.stats.connects_failed, 1);
            conn_free(c);
            return;
        }
        s.conns.push(c);
        return;
    }
    if (net_addr_classes(cmd.to) & cmd.deny) {
        NetAddrs one;
        one.at[0] = cmd.to;
        one.count = 1;
        net_deny_filter(one, cmd.deny, cmd.host, cmd.to.port);
        post_c(out, *c, IoStatus::Failed, Err::Denied);
        count(&s.stats.connects_failed, 1);
        conn_free(c);
        return;
    }
    if (c->owned) { // the backend's own connection to the one address
        NetAddrs one;
        one.at[0] = cmd.to;
        one.count = 1;
        c->race.begin(one, c->started, nullptr);
        if (owned_next(s, out, *c, c->started, Err::Io)) { conn_free(c); return; }
        s.conns.push(c);
        return;
    }
    if (!net_connect(cmd.to, &c->sock, &err)) {
        KV_INFO("net", "connect to %s: %s", AddrText(cmd.to).text, os_error_text(err ? err : (i32)Err::Io));
        post_c(out, *c, IoStatus::Failed, err ? err : (i32)Err::Io);
        count(&s.stats.connects_failed, 1);
        conn_free(c);
        return;
    }
    c->state = NetConnState::Connecting;
    c->ready = kNetWritable; // looked at in this pass: a loopback connect may be up already
    s.conns.push(c);
}

Handle net_splice_op(void* user, IoQueue& q, const IoSpliceRequest& req, IoStream* from, IoStream* to) {
    NetState& s = *(NetState*)user;
    Handle h = io_provider_begin(q, s.provider, "splice", req.priority, req.user, req.owner);
    if (h.is_null()) return h;
    net_record_request(s, h, "splice", 0.0);
    NetCmd c{};
    c.kind = NetCmdKind::Splice;
    c.h = h;
    c.conn = (NetConn*)io_stream_user(from);
    c.to = (NetConn*)io_stream_user(to);
    c.on = req.shut_after;
    os_mutex_lock(&s.lock);
    s.inbox.push(c);
    os_mutex_unlock(&s.lock);
    net_give_work(s, true);
    return h;
}

void net_splice_begin(NetState& s, Array<NetDone>& out, Handle h, NetConn* from, NetConn* to, bool shut_after) {
    from->splice_to = to;
    to->splice_from = from;
    from->splice_req = h;
    from->spliced = 0;
    from->shut_after = shut_after;
    splice_run(s, out, *from);
}

bool net_splice_cancel(NetState& s, Array<NetDone>& out, Handle h) {
    for (NetConn* c : s.conns) {
        if (!c->splice_to || c->splice_req != h) continue;
        splice_end(out, *c, IoStatus::Cancelled, Err::Cancelled);
        s.wake_loop = true;
        return true;
    }
    return false;
}

bool net_conn_cancel(NetState& s, Array<NetDone>& out, Handle h) {
    for (NetConn* c : s.handshaking) { // in the handshake thread's hands: Cancelled now, freed when it comes back
        if (c->req != h || atomic_load(&c->abandon, MO_RELAXED)) continue;
        post(out, h, IoStatus::Cancelled, Err::Cancelled);
        c->req = Handle{};
        hs_abandon(s, c);
        return true;
    }
    for (u32 i = 0; i < s.conns.len; ++i) {
        NetConn* c = s.conns[i];
        if (c->req != h || (c->state != NetConnState::Connecting && c->state != NetConnState::Resolving && c->state != NetConnState::Racing &&
                            c->state != NetConnState::Handshake)) continue;
        post(out, h, IoStatus::Cancelled, Err::Cancelled);
        if (c->state == NetConnState::Handshake) { socket_over(s, *c); io_stream_release(c->stream); }
        unlist(s.conns, i);
        conn_free(c);
        return true;
    }
    return false;
}

void net_guest_conn_drop(NetState& s, NetGuestConn* gc) {
    NetConn* c = gc->conn;
    if (gc->state == 1) {
        // Up: the holder's close, as a queue's holder closes; the thread sends what is
        // queued and frees the connection.
        if (c) c->gc = nullptr;
        io_stream_hold_close(gc->stream);
        gc->stream = nullptr;
        gc->conn = nullptr;
        return;
    }
    if (!c) return; // failed: nothing left of it
    c->gc = nullptr;
    gc->conn = nullptr;
    for (NetConn* k : s.handshaking) if (k == c) { hs_abandon(s, c); return; } // freed when it comes back
    for (u32 i = 0; i < s.conns.len; ++i) {
        if (s.conns[i] != c) continue;
        if (c->state == NetConnState::Handshake) { socket_over(s, *c); io_stream_release(c->stream); }
        unlist(s.conns, i);
        conn_free(c);
        return;
    }
}

void net_conns_serve(NetState& s, Array<NetDone>& out, f64 t, bool all, const NetSeams& seams) {
    for (u32 i = 0; i < s.conns.len;) {
        NetConn* c = s.conns[i];
        bool poked = atomic_exchange(&c->poked, 0u, MO_RELAXED) != 0; // the thread's own (serve_again)
        if (c->stream && io_stream_take_poke(c->stream)) poked = true; // the holder's
        f64 race_at = c->state == NetConnState::Racing ? c->race.next_time() : -1.0;
        bool due = all || poked || c->ready || c->state == NetConnState::Resolving ||
                   ((c->state == NetConnState::Connecting || c->state == NetConnState::Racing || c->state == NetConnState::Handshake) && t >= c->deadline) ||
                   (race_at >= 0.0 && t >= race_at) || (c->close_by > 0.0 && t >= c->close_by);
        c->ready = 0;
        if (due && serve(s, out, *c, t, seams)) {
            unlist(s.conns, i);
            conn_free(c);
            continue;
        }
        // Up as a socket, its handshake to run: into the handshake thread's hands.
        if (c->state == NetConnState::Handshake && !c->owned && hs_threaded(s) && hs_give(s, c)) { unlist(s.conns, i); continue; }
        ++i;
    }
}

void net_conns_items(NetState& s) {
    s.items.clear();
    s.item_conns.clear();
    for (NetConn* c : s.conns) {
        if (c->state == NetConnState::Resolving) continue; // the helper's answer wakes the thread
        if (c->state == NetConnState::Racing) {
            u32 before = s.items.len;
            c->race.items(s.items);
            for (u32 i = before; i < s.items.len; ++i) s.item_conns.push(c);
            continue;
        }
        if (c->state == NetConnState::Over) continue;
        if (c->owned && c->state != NetConnState::Resolving) continue; // no socket of net's: its session wakes the thread
        NetWaitItem it;
        if (c->state == NetConnState::Connecting) { it.fd = c->sock.fd; it.want_read = false; it.want_write = true; }
        else if (c->state == NetConnState::Up || c->state == NetConnState::Handshake) {
            it.fd = c->sock.fd;
            it.want_read = !c->in_end && !c->paused && c->close_by == 0.0 && !(c->tls && c->sock_end);
            it.want_write = c->want_write;
        }
        s.items.push(it);
        s.item_conns.push(c);
    }
}

f64 net_conns_deadline(const NetState& s) {
    f64 until = -1.0;
    auto at = [&](f64 d) { if (d >= 0.0 && (until < 0.0 || d < until)) until = d; };
    for (const NetConn* c : s.conns) {
        if (c->state == NetConnState::Connecting || c->state == NetConnState::Resolving || c->state == NetConnState::Racing ||
            c->state == NetConnState::Handshake) at(c->deadline);
        if (c->state == NetConnState::Resolving && c->seam_lookup) at(c->seam_ready);
        if (c->state == NetConnState::Racing) at(c->race.next_time());
        if (c->close_by > 0.0) at(c->close_by);
    }
    return until;
}

NetConn* net_conn_accepted(NetState& s, Handle fd, const NetAddr& peer, NetListen* l) {
    NetConn* c = mem_new<NetConn>();
    if (!c) { // turned away: the peer sees its connection closed
        NetSocket turned;
        turned.adopt(fd);
        turned.close();
        return nullptr;
    }
    c->net = &s;
    c->owner = l->owner;
    c->started = time_now();
    c->in_limit = l->in_limit;
    c->out_limit = l->out_limit;
    c->nodelay = true;
    c->sock.adopt(fd);
    c->stream = io_stream_make(c->in_limit, c->out_limit, &kNetStreamOps, &s, c);
    if (!c->stream) { conn_free(c); return nullptr; }
    c->info.peer = peer.family != NetFamily::None ? peer : c->sock.peer;
    c->info.local = c->sock.local;
    net_addr_format(c->info.peer, c->info.host, sizeof c->info.host);
    c->state = NetConnState::Up;
    c->ready = kNetReadable; // looked at in this pass: bytes may have come with it
    if (l->tls_ctx) {
        // Shakes hands first; it arrives when that ends (handshake()).
        c->tls_ctx = l->tls_ctx;
        c->tls_b = l->tls_b;
        c->deadline = c->started + l->handshake_seconds;
        c->tls_server = true; // its session is started at its first step, as a client's
        c->state = NetConnState::Handshake;
        c->hs_listener = l;
        atomic_add_fetch(&l->handshaking, 1u, MO_RELAXED);
    }
    count(&s.stats.conns_open, 1);
    s.conns.push(c);
    return c;
}

NetConn* net_conn_owned_accepted(NetState& s, NetListen* l) {
    NetConn* c = mem_new<NetConn>();
    if (!c) return nullptr;
    c->net = &s;
    c->owner = l->owner;
    c->started = time_now();
    c->in_limit = l->in_limit;
    c->out_limit = l->out_limit;
    c->nodelay = true;
    c->owned = true;
    c->tls_ctx = l->tls_ctx;
    c->tls_b = l->tls_b;
    NetAddr peer;
    c->tls = l->tls_b->accept(l->tls_listener, NetTlsWake{owned_wake, c}, &peer);
    if (!c->tls) { conn_free(c); return nullptr; }
    c->stream = io_stream_make(c->in_limit, c->out_limit, &kNetStreamOps, &s, c);
    if (!c->stream) { conn_free(c); return nullptr; } // its session ended with it: turned away
    c->info.peer = peer;
    net_addr_format(c->info.peer, c->info.host, sizeof c->info.host);
    c->deadline = c->started + l->handshake_seconds;
    c->tls_server = true;
    c->state = NetConnState::Handshake; // it arrives when that ends (handshake())
    c->hs_listener = l;
    atomic_add_fetch(&l->handshaking, 1u, MO_RELAXED);
    count(&s.stats.conns_open, 1);
    s.conns.push(c);
    serve_again(s, *c); // its first step starts the handshake
    return c;
}

void net_conns_drop_handshakes(NetState& s, NetListen* l) {
    for (NetConn* c : s.handshaking) { // the handshake thread's: freed when they come back, never an arrival
        if (c->hs_listener != l) continue;
        atomic_sub_fetch(&l->handshaking, 1u, MO_RELAXED);
        c->hs_listener = nullptr;
        hs_abandon(s, c);
    }
    for (u32 i = 0; i < s.conns.len;) {
        NetConn* c = s.conns[i];
        if (c->hs_listener != l) { ++i; continue; }
        atomic_sub_fetch(&l->handshaking, 1u, MO_RELAXED);
        socket_over(s, *c);
        io_stream_release(c->stream);
        unlist(s.conns, i);
        conn_free(c);
    }
}

void net_conn_nodelay(NetState& s, NetConn* c, bool on) {
    for (NetConn* k : s.conns) {
        if (k != c || k->state != NetConnState::Up) continue;
        if (k->owned) KV_INFO("net", "connection to %s: TCP_NODELAY is set at the connect with this TLS backend; not changed", AddrText(k->info.peer).text);
        else k->sock.set_nodelay(on);
        return;
    }
}

void net_conns_stop(NetState& s) {
    net_hs_stop(s); // first: what it holds comes back to be freed below its own list
    for (NetConn* c : s.conns) {
        if (c->stream) io_stream_release(c->stream);
        if (c->state == NetConnState::Up || c->state == NetConnState::Handshake) count(&s.stats.conns_open, (u64)-1);
        conn_free(c);
    }
    s.conns.free();
    s.items.free();
    s.item_conns.free();
}

} // namespace kv
