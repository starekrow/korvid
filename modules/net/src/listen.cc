// Korvid net: listeners on the thread (net.h, net slice 2 M5, N18). A listen is a request,
// bound here (Decided 7): the completion carries the listener, or the bind's error. Each
// connection it accepts is a connection of conn.cc's, up at once with its stream, posted as
// an arrival for the pump to begin a request of its own and complete onto the listener's
// owner's list. At `waiting` arrivals not yet taken the listener's sockets are left out of
// the wait, and the OS's backlog holds the rest, until a taken arrival pokes it.
//
// A TLS listener's connections shake hands first (conn.cc, handshake()) and arrive when
// that ends; those under way count against `waiting`, and at most kNetHandshakesAtOnce at
// once. Closing the listener drops them.
#include "net_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include <new>

namespace kv {

namespace {

void post(Array<NetDone>& out, Handle h, IoStatus status, i32 err, NetListen* l, IoStream* made, bool arrival) {
    NetDone d{};
    d.h = h;
    d.status = status;
    d.error = err;
    d.listener = l;
    d.made = made;
    d.owner = l ? l->owner : nullptr;
    d.arrival = arrival;
    out.push(d);
}

} // namespace

void net_listen_arrival(NetState& s, Array<NetDone>& out, NetListen* l, NetConn* c) {
    atomic_add_fetch(&l->untaken, 1u, MO_RELAXED);
    atomic_add_fetch(&l->accepted, (u64)1, MO_RELAXED);
    atomic_add_fetch(&s.stats.accepted, (u64)1, MO_RELAXED);
    post(out, Handle{}, IoStatus::Done, 0, l, c->stream, true);
    s.wake_loop = true;
}

bool net_listen_full(NetListen* l) {
    u32 shaking = atomic_load(&l->handshaking, MO_RELAXED);
    return atomic_load(&l->untaken, MO_ACQUIRE) + shaking >= l->waiting_limit || shaking >= kNetHandshakesAtOnce;
}

void net_listen_wake(void* user) {
    NetListen* l = (NetListen*)user;
    atomic_store(&l->poked, 1u, MO_RELAXED);
    net_give_work(*l->net, false);
}

void net_listen_free(NetListen* l) {
    if (l->tls_listener) l->tls_b->listen_close(l->tls_listener);
    l->tls_listener = nullptr;
    l->l.close();
    l->~NetListen();
    mem_free(l);
}

void net_listen_begin(NetState& s, Array<NetDone>& out, Handle h, const NetListenCmd& cmd, const void* owner) {
    NetListen* l = mem_new<NetListen>();
    if (!l) {
        KV_ERROR("net", "listen at port %u: no memory for the listener", cmd.at.family != NetFamily::None ? cmd.at.port : cmd.port);
        net_tls_config_free(cmd.tls); // the thread's to take: nobody else will
        post(out, h, IoStatus::Failed, Err::NoMemory, nullptr, nullptr, false);
        return;
    }
    l->net = &s;
    l->req = h;
    l->owner = owner;
    l->user = cmd.user;
    l->waiting_limit = cmd.waiting ? cmd.waiting : 1;
    l->in_limit = cmd.in_limit;
    l->out_limit = cmd.out_limit;
    l->l.backlog = cmd.backlog;
    l->handshake_seconds = cmd.handshake_seconds > 0.0 ? cmd.handshake_seconds : 10.0;
    i32 err = 0;
    if (cmd.tls) {
        char what[64];
        format(what, sizeof what, "listen at port %u", cmd.at.family != NetFamily::None ? cmd.at.port : cmd.port);
        const NetTls* kept = nullptr;
        l->tls_ctx = net_tls_context(s, cmd.tls, &kept, &l->tls_b, what, &err);
        l->require_peer = kept && kept->require_peer;
        if (!l->tls_ctx) {
            post(out, h, IoStatus::Failed, err, nullptr, nullptr, false);
            net_listen_free(l);
            return;
        }
    }
    bool ok;
    if (l->tls_ctx && l->tls_b->owns) {
        // The backend's own listener (net slice 5): no socket of net's. `l` holds what it bound.
        NetTlsBound bound;
        l->tls_listener = l->tls_b->listen(l->tls_ctx, cmd.port, cmd.scope, cmd.at, cmd.backlog, NetTlsWake{net_listen_wake, l}, &bound, &err);
        ok = l->tls_listener != nullptr;
        l->l.port = bound.port;
        l->l.families = bound.families;
    } else ok = cmd.at.family != NetFamily::None ? l->l.open(cmd.at, &err) : l->l.open(cmd.port, cmd.scope, &err);
    if (!ok) {
        KV_INFO("net", "listen at port %u: %s", cmd.at.family != NetFamily::None ? cmd.at.port : cmd.port, os_error_text(err));
        post(out, h, IoStatus::Failed, err ? err : (i32)Err::Io, nullptr, nullptr, false);
        net_listen_free(l);
        return;
    }
    atomic_add_fetch(&s.stats.listeners, (u64)1, MO_RELAXED);
    l->ready = kNetReadable; // looked at in this pass: someone may be waiting already
    s.listens.push(l);
    post(out, h, IoStatus::Done, 0, l, nullptr, false);
    l->req = Handle{};
}

void net_listens_serve(NetState& s, Array<NetDone>& out, bool all) {
    for (u32 i = 0; i < s.listens.len;) {
        NetListen* l = s.listens[i];
        if (l->closed) {
            net_conns_drop_handshakes(s, l); // nobody's yet: they go with it
            // Out of the thread's list; freed by the pump, after any arrival posted before this.
            s.listens[i] = s.listens.last();
            s.listens.pop();
            NetDone d{};
            d.listener = l;
            d.gone = true;
            out.push(d);
            continue;
        }
        ++i;
        bool poked = atomic_exchange(&l->poked, 0u, MO_RELAXED) != 0;
        if (!all && !poked && !l->ready) continue;
        l->ready = 0;
        while (l->tls_listener && !net_listen_full(l)) { // the backend's: each waiting one shakes hands
            if (!net_conn_owned_accepted(s, l)) break;
        }
        while (!l->tls_listener && !net_listen_full(l)) {
            NetAddr peer;
            Handle fd = l->l.accept(&peer);
            if (!os_handle_open(fd)) break;
            NetConn* c = net_conn_accepted(s, fd, peer, l);
            if (!c) continue; // no memory for its stream, or its TLS would not start: turned away
            if (c->state == NetConnState::Up) net_listen_arrival(s, out, l, c); // else when its handshake ends
        }
    }
}

void net_listen_close(NetState&, NetListen* l) {
    l->closed = true; // freed by the next pass's serve, which no item names after this one
    if (l->tls_listener) l->tls_b->listen_close(l->tls_listener);
    l->tls_listener = nullptr;
    l->l.close();
}

void net_listens_stop(NetState& s) {
    for (NetListen* l : s.listens) net_listen_free(l);
    s.listens.free();
    s.item_listens.free();
}

} // namespace kv
