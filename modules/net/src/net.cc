// Korvid net: the provider on the queue, the net thread, and lookups (net.h, net slice 2
// M2). The main thread and the thread meet in three places. The inbox: what the main
// thread asks (a request, a cancel), pushed under `lock`. The outbox: what the thread
// finished, pushed under the same lock and swapped out by the pump, which looks at an
// atomic count first so a pump with nothing finished takes no lock. And the wake: the
// thread says it is going to sleep (`sleeping`) and then looks at `work` once more; whoever
// gives it work (the main thread, a lookup's helper) adds to `work` and wakes it only if
// it said so. So a sleep is ended by one wake at most, however many things arrive.
#include "net_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"
#include "korvid/idna/idna.h"
#include "korvid/platform/io_provider.h"
#include <new>
#include <string.h>

namespace kv {

namespace {

constexpr u32 kLookupsAtOnce = 4;

// The queues net is attached to, and its state on each: the main thread's.
struct NetAttached { IoQueue* q; NetState* s; };
NetAttached g_nets[kIoProviders];

f64 now() { return time_now(); }

// Two lists trade places: each keeps the block it grew, so a pass allocates nothing once
// the lists have their size.
template <class T> void swap_lists(Array<T>& a, Array<T>& b) { Array<T> t = a; a = b; b = t; }

// An item out of an unordered list.
template <class T> void unlist(Array<T>& a, u32 i) { a[i] = a.last(); a.pop(); }

void post(NetState& s, Array<NetDone>& out, const NetDone& d) { (void)s; out.push(d); }

} // namespace

// The main thread, or a helper: something for the thread to do.
void net_give_work(NetState& s, bool from_main) {
    atomic_add_fetch(&s.work, 1u, MO_SEQ_CST);
    if (atomic_exchange(&s.sleeping, 0u, MO_SEQ_CST)) {
        if (from_main) atomic_add_fetch(&s.stats.main_wakes, (u64)1, MO_RELAXED);
        s.waker.wake();
    }
}

void net_record_request(NetState& s, Handle h, const char* what, f64 seconds) {
    NetRecord r{};
    r.h = h;
    r.began = time_now();
    r.seconds = seconds;
    r.by = mem_owner();
    format(r.what, sizeof r.what, "%s", what);
    s.open_requests.push(r);
}

const char* net_module_name(u16 by) {
    const char* const* names = mem_module_names();
    u32 count = mem_module_name_count();
    u32 i = by ? (u32)(by - 1) : count ? count - 1 : ~0u; // outside any module: the program's own
    return names && i < count && names[i] ? names[i] : "the program";
}

void net_lookup_answered(void* user) { net_give_work(*(NetState*)user, false); }

bool net_name_ascii(const char* host, PathBuf& ascii, i32* err) {
    NetAddr literal;
    if (net_addr_parse(host, &literal, 0)) { ascii.set(host); return true; } // an address: the platform answers it, or refuses one with a port
    const char* why = nullptr;
    i32 e = 0;
    if (idna_from_utf8(host, ascii, &why, &e)) return true;
    KV_WARN("net", "'%s': %s", host, why ? why : os_error_text(e));
    if (err) *err = e ? e : (i32)Err::Invalid;
    return false;
}

bool net_is_localhost(const char* name) {
    usize n = strlen(name);
    if (n && name[n - 1] == '.') --n;
    if (n < 9 || strncmp(name + n - 9, "localhost", 9) != 0) return false;
    return n == 9 || name[n - 10] == '.';
}

namespace {

// The answer as a completion's bytes, from the request's allocator.
IoBytes answer_bytes(Allocator* alloc, const NetAddrs& a) {
    IoBytes b;
    b.alloc = alloc ? alloc : mem_general();
    b.data = (u8*)alloc_in(b.alloc, sizeof(NetAddrs) + 1);
    if (!b.data) return IoBytes{};
    memcpy(b.data, &a, sizeof a);
    b.data[sizeof a] = 0;
    b.size = sizeof a;
    return b;
}

void done_lookup(NetState& s, Array<NetDone>& out, NetLookup& l, i32 err, const NetAddrs* a) {
    NetDone d{};
    d.h = l.h;
    if (err == Err::Cancelled) { d.status = IoStatus::Cancelled; d.error = err; atomic_add_fetch(&s.stats.lookups_cancelled, (u64)1, MO_RELAXED); }
    else if (err) { d.status = IoStatus::Failed; d.error = err; atomic_add_fetch(&s.stats.lookups_failed, (u64)1, MO_RELAXED); }
    else {
        d.status = IoStatus::Done;
        d.bytes = answer_bytes(l.alloc, *a);
        if (!d.bytes.data) { d.status = IoStatus::Failed; d.error = Err::NoMemory; }
    }
    post(s, out, d);
    l.host.free();
    l.ascii.free();
}

// A lookup taken from the inbox: its name made ASCII, then waiting its turn.
void lookup_begin(NetState& s, Array<NetDone>& out, NetLookup& l) {
    i32 err = 0;
    if (!net_name_ascii(l.host.c_str(), l.ascii, &err)) { done_lookup(s, out, l, err, nullptr); return; }
    s.waiting.push(l);
}

// The waiting lookup to start next: the highest priority, then the oldest.
u32 next_waiting(const NetState& s) {
    u32 best = 0;
    for (u32 i = 1; i < s.waiting.len; ++i) {
        const NetLookup& a = s.waiting[i];
        const NetLookup& b = s.waiting[best];
        if ((u8)a.priority > (u8)b.priority || (a.priority == b.priority && a.seq < b.seq)) best = i;
    }
    return best;
}

void lookup_start(NetState& s, Array<NetDone>& out, NetLookup& l, const NetSeams& seams) {
    NetAddr literal;
    bool platform_answers = net_addr_parse(l.ascii.c_str(), &literal, 0) || net_is_localhost(l.ascii.c_str());
    if (seams.answer && !platform_answers) {
        f64 after = 0.0;
        l.seam = true;
        l.seam_err = seams.answer(seams.user, l.ascii.c_str(), l.port, l.only, &l.seam_out, &after);
        l.ready_at = now() + (after > 0.0 ? after : 0.0);
        s.running.push(l);
        return;
    }
    i32 err = 0;
    l.job = net_lookup_start(l.ascii.c_str(), l.port, l.only, net_lookup_answered, &s, &err);
    if (!l.job) { done_lookup(s, out, l, err ? err : (i32)Err::Io, nullptr); return; }
    s.running.push(l);
}

// One lookup running: answered, past its deadline, or still out. True when it is over.
bool lookup_poll(NetState& s, Array<NetDone>& out, NetLookup& l, f64 t) {
    if (l.seam) {
        if (t >= l.ready_at) { done_lookup(s, out, l, l.seam_err, &l.seam_out); return true; }
    } else {
        NetAddrs a;
        i32 err = 0;
        if (net_lookup_take(l.job, &a, &err)) { l.job = nullptr; done_lookup(s, out, l, err, &a); return true; }
    }
    if (t >= l.deadline) {
        if (l.job) { net_lookup_cancel(l.job); l.job = nullptr; }
        done_lookup(s, out, l, Err::TimedOut, nullptr);
        return true;
    }
    return false;
}

void lookup_cancel(NetState& s, Array<NetDone>& out, Handle h) {
    for (u32 i = 0; i < s.waiting.len; ++i) {
        if (s.waiting[i].h != h) continue;
        NetLookup l = s.waiting[i];
        unlist(s.waiting, i);
        done_lookup(s, out, l, Err::Cancelled, nullptr);
        return;
    }
    for (u32 i = 0; i < s.running.len; ++i) {
        if (s.running[i].h != h) continue;
        NetLookup l = s.running[i];
        unlist(s.running, i);
        if (l.job) net_lookup_cancel(l.job); // its answer is dropped when it comes
        done_lookup(s, out, l, Err::Cancelled, nullptr);
        return;
    }
}

// One pass of the thread's work: the inbox taken, every lookup moved on, what finished
// posted. *wait_until: the nearest deadline (-1: none).
void pass(NetState& s, f64* wait_until) {
    atomic_exchange(&s.work, 0u, MO_SEQ_CST);
    atomic_add_fetch(&s.stats.passes, (u64)1, MO_RELAXED);
    Array<NetCmd>& cmds = s.taken;
    Array<NetDone>& out = s.finished;
    NetSeams seams;
    os_mutex_lock(&s.lock);
    swap_lists(cmds, s.inbox);
    seams = s.seams;
    os_mutex_unlock(&s.lock);
    // What the last wait found, onto the connections it was about (built in their order).
    for (u32 i = 0; i < s.items.len; ++i) {
        if (s.item_conns[i]) s.item_conns[i]->ready |= s.items[i].got;
        else s.item_listens[i]->ready |= s.items[i].got;
        s.items[i].got = 0;
    }
    for (NetCmd& c : cmds) {
        if (c.kind == NetCmdKind::Lookup) lookup_begin(s, out, c.lookup);
        else if (c.kind == NetCmdKind::Connect) net_conn_begin(s, out, c.h, c.connect, c.owner, seams);
        else if (c.kind == NetCmdKind::Nodelay) net_conn_nodelay(s, c.conn, c.on);
        else if (c.kind == NetCmdKind::Listen) net_listen_begin(s, out, c.h, c.listen, c.owner);
        else if (c.kind == NetCmdKind::CloseListen) net_listen_close(s, c.listener);
        else if (c.kind == NetCmdKind::Splice) net_splice_begin(s, out, c.h, c.conn, c.to, c.on);
        else if (c.kind == NetCmdKind::Cancel) { if (!net_conn_cancel(s, out, c.h) && !net_splice_cancel(s, out, c.h)) lookup_cancel(s, out, c.h); }
    }
    cmds.clear();
    net_hs_collect(s, out); // handshakes the other thread has ended: up or failed, before the serve
    f64 t = now();
    net_listens_serve(s, out, !s.threaded);
    net_conns_serve(s, out, t, !s.threaded, seams);
    for (u32 i = 0; i < s.running.len;) {
        if (lookup_poll(s, out, s.running[i], t)) { unlist(s.running, i); continue; }
        ++i;
    }
    while (s.running.len < kLookupsAtOnce && s.waiting.len) {
        u32 k = next_waiting(s);
        NetLookup l = s.waiting[k];
        unlist(s.waiting, k);
        if (t >= l.deadline) { done_lookup(s, out, l, Err::TimedOut, nullptr); continue; }
        lookup_start(s, out, l, seams);
        // One answered at once (a literal, localhost) is collected now, not a sleep later.
        if (s.running.len && lookup_poll(s, out, s.running[s.running.len - 1], t)) s.running.pop();
    }
    // The guests' passes, after the connections they hold are served: what arrived is
    // theirs to read now, and what they write goes out in the next pass, at once.
    f64 guests_until = -1.0;
    os_mutex_lock(&s.guest_lock);
    s.pass_out = &out;
    s.pass_seams = seams;
    for (u32 g = 0; g < kNetGuests; ++g) {
        if (!s.guest_live[g]) continue;
        const NetGuest& G = s.guests[g];
        if (G.pass) G.pass(G.user, now());
        f64 d = G.deadline ? G.deadline(G.user) : -1.0;
        if (d >= 0.0 && (guests_until < 0.0 || d < guests_until)) guests_until = d;
    }
    s.pass_out = nullptr;
    os_mutex_unlock(&s.guest_lock);
    atomic_store(&s.stats.lookups_waiting, (u64)s.waiting.len, MO_RELAXED);
    atomic_store(&s.stats.lookups_running, (u64)s.running.len, MO_RELAXED);
    f64 until = -1.0;
    for (const NetLookup& l : s.running) {
        f64 d = l.seam && l.ready_at < l.deadline ? l.ready_at : l.deadline;
        if (until < 0.0 || d < until) until = d;
    }
    for (const NetLookup& l : s.waiting) if (until < 0.0 || l.deadline < until) until = l.deadline;
    f64 conns_until = net_conns_deadline(s);
    if (conns_until >= 0.0 && (until < 0.0 || conns_until < until)) until = conns_until;
    if (guests_until >= 0.0 && (until < 0.0 || guests_until < until)) until = guests_until;
    *wait_until = until;
    net_conns_items(s);
    s.item_listens.clear();
    for (u32 i = 0; i < s.items.len; ++i) s.item_listens.push(nullptr);
    for (NetListen* l : s.listens) {
        if (l->closed || net_listen_full(l)) continue; // full: the backlog holds the rest
        for (Handle fd : l->l.fds) {
            if (!os_handle_open(fd)) continue;
            NetWaitItem it;
            it.fd = fd;
            s.items.push(it);
            s.item_conns.push(nullptr);
            s.item_listens.push(l);
        }
    }
    bool wake = s.wake_loop || out.len;
    s.wake_loop = false;
    if (out.len) {
        os_mutex_lock(&s.lock);
        for (const NetDone& d : out) s.outbox.push(d);
        atomic_store(&s.outbox_count, s.outbox.len, MO_RELEASE);
        os_mutex_unlock(&s.lock);
        out.clear();
    }
    if (wake && s.threaded) io_provider_wake(*s.q); // once a pass, however much it moved
}

thread_local bool t_net_thread = false;

void thread_main(void* arg) {
    NetState& s = *(NetState*)arg;
    t_net_thread = true;
    (void)t_net_thread;
    io_warn_blocking_on_thread("net"); // one slow call here stalls every connection
    for (;;) {
        f64 t0 = now();
        f64 until = -1.0;
        pass(s, &until);
        f64 t1 = now();
        atomic_store(&s.stats.busy_ns, atomic_load(&s.stats.busy_ns, MO_RELAXED) + (u64)((t1 - t0) * 1e9), MO_RELAXED);
        net_max(&s.stats.longest_pass_ns, (u64)((t1 - t0) * 1e9));
        os_mutex_lock(&s.lock);
        bool stop = s.stop;
        os_mutex_unlock(&s.lock);
        if (stop) break;
        // Going to sleep: said first, then one more look for work given meanwhile.
        atomic_store(&s.sleeping, 1u, MO_SEQ_CST);
        if (atomic_load(&s.work, MO_SEQ_CST)) { atomic_store(&s.sleeping, 0u, MO_SEQ_CST); continue; }
        atomic_add_fetch(&s.stats.sleeps, (u64)1, MO_RELAXED);
        f64 seconds = until < 0.0 ? -1.0 : until - now();
        if (until >= 0.0 && seconds < 0.0) seconds = 0.0;
        io_blocking_meant(true);
        net_wait_many(s.items.data, s.items.len, &s.waker, seconds);
        io_blocking_meant(false);
        atomic_store(&s.sleeping, 0u, MO_SEQ_CST);
    }
}

// The thread, at the first request. False: it would not start, and the state is Inline.
void start_thread(NetState& s) {
    if (s.started || !s.threaded) return;
    i32 err = 0;
    if (!s.waker.open(&err) || !os_thread_start(&s.thread, thread_main, &s)) {
        KV_WARN("net", "the net thread would not start (%s): its work is done at each pump instead", os_error_text(err ? err : (i32)Err::Io));
        s.waker.close();
        s.threaded = false;
        return;
    }
    s.started = true;
    atomic_store(&s.stats_thread, 1u, MO_RELAXED);
}

// ---- Listeners' handles (the main thread's) ------------------------------------------------

void* listen_resolve(kv_handle h, void* ctx) { return ((NetState*)ctx)->listen_pool->get(Handle{h}); }

int listen_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    NetState& s = *(NetState*)ctx;
    NetListenSlot* slot = s.listen_pool->get(Handle{h});
    if (!slot) return format(out, cap, "stale");
    const NetListen* l = slot->l;
    const bool v4 = (l->l.families & kNetV4) != 0, v6 = (l->l.families & kNetV6) != 0;
    return format(out, cap, "%s%s%s port %u, %llu accepted, %u waiting", v4 ? "IPv4" : "", v4 && v6 ? " and " : "", v6 ? "IPv6" : "",
                  l->l.port, (unsigned long long)atomic_load(&l->accepted, MO_RELAXED), atomic_load(&l->untaken, MO_RELAXED));
}

// The handle for a listener the thread bound: the completion's `made`.
Handle listen_slot(NetState& s, IoQueue&, NetListen* l, u16 by) {
    if (!s.listen_pool) {
        s.listen_pool = mem_new<Pool<NetListenSlot>>();
        if (!s.listen_pool) { KV_ERROR("net", "no memory for the listeners' handles"); return Handle{}; }
        kv_handle_kind_desc desc{};
        desc.name     = "net.listener";
        desc.type_key = type_key<NetListenSlot>();
        desc.ctx      = &s;
        desc.resolve  = listen_resolve;
        desc.describe = listen_describe;
        desc.flags    = KV_HANDLE_GENERATIONAL;
        s.listen_kind = handle_kind_register(desc);
        if (s.listen_kind) s.listen_pool->use_kind(s.listen_kind);
        s.listen_pool->init(4096);
    }
    l->slot = s.listen_pool->create(NetListenSlot{l, l->owner, by});
    return l->slot;
}

// The handle stale at once; the thread closes the sockets and gives the listener back.
void close_listener(NetState& s, Handle h) {
    NetListenSlot* slot = s.listen_pool ? s.listen_pool->get(h) : nullptr;
    if (!slot) return;
    NetCmd c{};
    c.kind = NetCmdKind::CloseListen;
    c.listener = slot->l;
    s.listen_pool->destroy(h);
    os_mutex_lock(&s.lock);
    s.inbox.push(c);
    os_mutex_unlock(&s.lock);
    net_give_work(s, true);
}

// ---- The provider --------------------------------------------------------------------------

// A request's record off the open list, into *out if given.
bool take_record(NetState& s, Handle h, NetRecord* out) {
    for (u32 i = 0; i < s.open_requests.len; ++i) {
        if (s.open_requests[i].h != h) continue;
        if (out) *out = s.open_requests[i];
        s.open_requests[i] = s.open_requests.last();
        s.open_requests.pop();
        return true;
    }
    return false;
}

void provider_pump(void* user, IoQueue& q) {
    NetState& s = *(NetState*)user;
    ++s.pumps;
    if (!s.threaded) { f64 until; pass(s, &until); }
    if (!atomic_load(&s.outbox_count, MO_ACQUIRE)) return; // nothing finished: one atomic read
    ++s.pumps_collected;
    Array<NetDone>& got = s.collected;
    os_mutex_lock(&s.lock);
    swap_lists(got, s.outbox);
    atomic_store(&s.outbox_count, 0u, MO_RELAXED);
    os_mutex_unlock(&s.lock);
    for (NetDone& d : got) {
        if (d.gone) { net_listen_free(d.listener); continue; }
        IoCompletion c{};
        c.request = d.h;
        c.status = d.status;
        c.error = d.error;
        c.bytes = d.bytes;
        c.written = (usize)d.written;
        if (d.made) c.made = io_stream_adopt(q, d.made, d.owner);
        NetRecord rec{};
        bool had = !d.arrival && take_record(s, d.h, &rec);
        if (!c.made.is_null() && d.made) {
            NetRecord st{};
            st.h = c.made;
            st.began = time_now();
            st.by = had ? rec.by : (d.listener && d.listener->slot.bits && s.listen_pool && s.listen_pool->get(d.listener->slot) ? s.listen_pool->get(d.listener->slot)->by : 0);
            format(st.what, sizeof st.what, "%s", rec.what);
            s.open_streams.push(st);
        }
        if (d.arrival) {
            // A connection a listener took: a request of its own, the listener's owner's.
            NetListen* l = d.listener;
            char what[96], peer[kNetAddrText];
            NetConnInfo info;
            net_conn_info(q, c.made, &info);
            net_addr_format(info.peer, peer, sizeof peer);
            format(what, sizeof what, "accepted %s", peer);
            c.request = io_provider_begin(q, s.provider, what, IoPriority::Normal, l->user, l->owner);
            if (c.request.is_null()) { // the provider holds all it may: turned away
                q.close(c.made);
                atomic_sub_fetch(&l->untaken, 1u, MO_RELEASE);
                atomic_store(&l->poked, 1u, MO_RELAXED);
                continue;
            }
            if (io_provider_complete(q, c)) { ++s.completed; s.arrivals.push(NetState::Arrival{c.request, l->slot}); }
            continue;
        }
        if (d.listener) c.made = listen_slot(s, q, d.listener, had ? rec.by : 0);
        if (d.listener && c.made.is_null() && c.status == IoStatus::Done) { // no handle for it: the listen fails, and its sockets close
            c.status = IoStatus::Failed;
            c.error = Err::NoMemory;
            NetCmd close{};
            close.kind = NetCmdKind::CloseListen;
            close.listener = d.listener;
            os_mutex_lock(&s.lock);
            s.inbox.push(close);
            os_mutex_unlock(&s.lock);
            net_give_work(s, true);
            d.listener = nullptr; // closed: not again below
        }
        if (io_provider_complete(q, c)) ++s.completed;
        else { // no longer out: io_provider_remove completed it
            if (c.bytes.data) c.bytes.free();
            if (!c.made.is_null() && d.made) q.close(c.made);
            if (d.listener) close_listener(s, c.made);
        }
    }
    got.clear();
}

void provider_taken(void* user, Handle request) {
    NetState& s = *(NetState*)user;
    for (u32 i = 0; i < s.arrivals.len; ++i) {
        if (s.arrivals[i].req != request) continue;
        if (NetListenSlot* slot = s.listen_pool ? s.listen_pool->get(s.arrivals[i].listener) : nullptr) {
            atomic_sub_fetch(&slot->l->untaken, 1u, MO_RELEASE);
            atomic_store(&slot->l->poked, 1u, MO_RELAXED);
            net_give_work(s, true); // room again: the thread accepts the next
        }
        s.arrivals[i] = s.arrivals.last();
        s.arrivals.pop();
        return;
    }
}

bool provider_cancel(void* user, Handle request) {
    NetState& s = *(NetState*)user;
    NetCmd c{};
    c.kind = NetCmdKind::Cancel;
    c.h = request;
    os_mutex_lock(&s.lock);
    s.inbox.push(c);
    os_mutex_unlock(&s.lock);
    net_give_work(s, true);
    return true;
}

void provider_owner_gone(void* user, const void* owner) {
    NetState& s = *(NetState*)user;
    if (!s.listen_pool) return;
    for (u32 i = 0; i < s.listen_pool->len; ++i)
        if (s.listen_pool->is_alive(i) && s.listen_pool->items[i].owner == owner) close_listener(s, s.listen_pool->handle_at(i));
}

void free_lookup(NetLookup& l) {
    if (l.job) net_lookup_cancel(l.job);
    l.job = nullptr;
    l.host.free();
    l.ascii.free();
}

void provider_stop(void* user) {
    NetState* s = (NetState*)user;
    if (s->started) {
        os_mutex_lock(&s->lock);
        s->stop = true;
        os_mutex_unlock(&s->lock);
        atomic_add_fetch(&s->work, 1u, MO_SEQ_CST);
        s->waker.wake();
        os_thread_join(&s->thread);
        s->waker.close();
    }
    for (NetCmd& c : s->inbox) {
        if (c.kind == NetCmdKind::Lookup) free_lookup(c.lookup);
        else if (c.kind == NetCmdKind::Connect) net_tls_config_free(c.connect.tls);
        else if (c.kind == NetCmdKind::Listen) net_tls_config_free(c.listen.tls);
    }
    // Every connection's socket closed and its stream released (a stream in the outbox,
    // never adopted, is a connection's too: it goes with it). Every listener closed and freed,
    // those the thread had let go of (in the outbox, `gone`) too.
    for (u32 g = 0; g < kNetGuests; ++g) { // what they hold is closed first, while net's connections are there to close
        if (s->guest_live[g] && s->guests[g].stop) s->guests[g].stop(s->guests[g].user);
        s->guest_live[g] = false;
    }
    net_conns_stop(*s);
    net_listens_stop(*s);
    net_tls_contexts_free(*s); // after every session that was made with one
    for (NetDone& d : s->outbox) if (d.gone) net_listen_free(d.listener);
    for (NetDone& d : s->finished) if (d.gone) net_listen_free(d.listener);
    s->arrivals.free();
    s->open_requests.free();
    s->open_streams.free();
    if (s->listen_pool) {
        if (s->listen_kind) kv_handle_kind_unregister(s->listen_kind);
        s->listen_pool->free();
        mem_free(s->listen_pool);
        s->listen_pool = nullptr;
    }
    for (NetLookup& l : s->waiting) free_lookup(l);
    for (NetLookup& l : s->running) free_lookup(l);
    for (NetDone& d : s->outbox) if (d.bytes.data) d.bytes.free();
    for (NetDone& d : s->finished) if (d.bytes.data) d.bytes.free();
    s->inbox.free();
    s->taken.free();
    s->waiting.free();
    s->running.free();
    s->outbox.free();
    s->finished.free();
    s->collected.free();
    os_mutex_destroy(&s->lock);
    os_mutex_destroy(&s->hs_lock);
    os_mutex_destroy(&s->guest_lock);
    for (NetAttached& a : g_nets) if (a.s == s) a = NetAttached{};
    s->~NetState();
    mem_free(s);
}

NetState* state_of(const IoQueue& q) {
    for (const NetAttached& a : g_nets) if (a.q == &q) return a.s;
    return nullptr;
}

} // namespace

bool net_attach(IoQueue& q, Allocator* storage, u32 max_conns, NetBackend b) {
    if (state_of(q)) { KV_ERROR("net", "net_attach: this queue has net already"); return false; }
    NetAttached* slot = nullptr;
    for (NetAttached& a : g_nets) if (!a.q) { slot = &a; break; }
    if (!slot) return false;
    NetState* s = mem_new<NetState>();
    if (!s) { KV_ERROR("net", "net_attach: no memory for its state"); return false; }
    s->q = &q;
    s->storage = storage;
    s->max_conns = max_conns ? max_conns : 64;
    s->threaded = b != NetBackend::Inline;
    s->inbox.alloc = s->taken.alloc = s->outbox.alloc = s->finished.alloc = s->collected.alloc = storage;
    s->waiting.alloc = s->running.alloc = storage;
    s->conns.alloc = storage;
    s->items.alloc = storage;
    s->item_conns.alloc = storage;
    s->item_listens.alloc = s->listens.alloc = storage;
    s->arrivals.alloc = storage;
    s->open_requests.alloc = s->open_streams.alloc = storage;
    s->tls_contexts.alloc = storage;
    os_mutex_init(&s->lock);
    os_mutex_init(&s->hs_lock);
    os_mutex_init(&s->guest_lock);
    IoProvider p;
    p.name = "net";
    p.user = s;
    p.requests = s->max_conns + 64; // connections and listeners, and the requests about them
    p.pump = provider_pump;
    p.cancel = provider_cancel;
    p.owner_gone = provider_owner_gone;
    p.stop = provider_stop;
    p.taken = provider_taken;
    s->provider = io_provider_add(q, p);
    if (!s->provider) {
        os_mutex_destroy(&s->hs_lock);
        os_mutex_destroy(&s->guest_lock);
        os_mutex_destroy(&s->lock);
        s->~NetState();
        mem_free(s);
        return false;
    }
    *slot = NetAttached{&q, s};
    return true;
}

void net_detach(IoQueue& q) {
    NetState* s = state_of(q);
    if (s) io_provider_remove(q, s->provider); // stop: the state goes with it
}

bool net_attached(const IoQueue& q) { return state_of(q) != nullptr; }

NetState* net_state(const IoQueue& q) { return state_of(q); }

Handle net_lookup(IoQueue& q, const NetLookupRequest& req) {
    NetState* s = state_of(q);
    if (!s) { KV_ERROR("net", "net_lookup: net is not attached to this queue"); return Handle{}; }
    if (!req.host || !*req.host) { KV_ERROR("net", "net_lookup: no host"); return Handle{}; }
    char what[300];
    format(what, sizeof what, "lookup %s", req.host);
    Handle h = io_provider_begin(q, s->provider, what, req.priority, req.user, req.owner);
    if (h.is_null()) return h;
    net_record_request(*s, h, what, req.seconds);
    start_thread(*s);
    NetCmd c{};
    c.kind = NetCmdKind::Lookup;
    c.h = h;
    NetLookup& l = c.lookup;
    l.h = h;
    l.host.set(req.host); // the name's copy: the only allocation a request makes here
    l.port = req.port;
    l.only = req.only;
    l.deadline = now() + (req.seconds > 0.0 ? req.seconds : 0.0);
    l.alloc = req.alloc;
    l.priority = req.priority;
    l.seq = s->next_seq++;
    os_mutex_lock(&s->lock);
    s->inbox.push(c);
    os_mutex_unlock(&s->lock);
    atomic_add_fetch(&s->stats.lookups, (u64)1, MO_RELAXED);
    ++s->requests;
    net_give_work(*s, true);
    return h;
}

bool net_connect_cmd(const NetConnectRequest& req, NetConnectCmd* k, const char* who) {
    *k = NetConnectCmd{};
    if (req.to.family != NetFamily::None) {
        k->to = req.to;
        if (!k->to.port) k->to.port = req.port;
        net_addr_format(k->to, k->host, sizeof k->host, false);
    } else if (req.host && *req.host) {
        format(k->host, sizeof k->host, "%s", req.host); // a name, or a literal: the thread's to read
        k->port = req.port;
        if (!net_addr_parse(req.host, &k->to, req.port)) k->to = NetAddr{};
    } else {
        KV_ERROR("net", "%s: no host and no address", who);
        return false;
    }
    if (!k->to.port && !k->port) { KV_ERROR("net", "%s to %s: no port", who, k->host); return false; }
    k->tls = net_tls_copy(req.tls, false); // the request's one allocation (Decided 4)
    if (!k->tls && (req.tls || net_tls_every_connection())) { KV_ERROR("net", "%s to %s: no memory for its TLS settings", who, k->host); return false; }
    k->deadline = now() + (req.seconds > 0.0 ? req.seconds : 0.0);
    k->in_limit = req.in_limit ? req.in_limit : 256 * 1024;
    k->out_limit = req.out_limit ? req.out_limit : 256 * 1024;
    k->nodelay = req.nodelay;
    k->deny = req.deny;
    return true;
}

Handle net_connect(IoQueue& q, const NetConnectRequest& req) {
    NetState* s = state_of(q);
    if (!s) { KV_ERROR("net", "net_connect: net is not attached to this queue"); return Handle{}; }
    NetCmd c{};
    c.kind = NetCmdKind::Connect;
    c.owner = req.owner;
    NetConnectCmd& k = c.connect;
    if (!net_connect_cmd(req, &k, "net_connect")) return Handle{};
    char what[320];
    format(what, sizeof what, "connect %s%s", k.host, req.tls ? " (TLS)" : "");
    Handle h = io_provider_begin(q, s->provider, what, req.priority, req.user, req.owner);
    if (h.is_null()) { net_tls_config_free(k.tls); return h; }
    net_record_request(*s, h, what, req.seconds);
    start_thread(*s);
    c.h = h;
    os_mutex_lock(&s->lock);
    s->inbox.push(c);
    os_mutex_unlock(&s->lock);
    ++s->requests;
    net_give_work(*s, true);
    return h;
}

// ---- Guests (guest.h) -------------------------------------------------------------------------

u32 net_guest_add(IoQueue& q, const NetGuest& g) {
    NetState* s = state_of(q);
    if (!s) { KV_ERROR("net", "net_guest_add(%s): net is not attached to this queue", g.name); return 0; }
    os_mutex_lock(&s->guest_lock);
    u32 id = 0;
    for (u32 i = 0; i < kNetGuests; ++i) {
        if (s->guest_live[i]) continue;
        s->guests[i] = g;
        s->guest_live[i] = true;
        id = i + 1;
        break;
    }
    os_mutex_unlock(&s->guest_lock);
    if (!id) KV_ERROR("net", "net_guest_add(%s): %u guests already", g.name, kNetGuests);
    return id;
}

void net_guest_remove(IoQueue& q, u32 guest) {
    NetState* s = state_of(q);
    if (!s || !guest || guest > kNetGuests) return;
    os_mutex_lock(&s->guest_lock); // a pass under way ends first
    s->guest_live[guest - 1] = false;
    os_mutex_unlock(&s->guest_lock);
}

void net_guest_start(IoQueue& q) {
    NetState* s = state_of(q);
    if (!s) return;
    start_thread(*s);
    net_give_work(*s, true);
}

void net_guest_wake(IoQueue& q) {
    if (NetState* s = state_of(q)) net_give_work(*s, false);
}

NetGuestConn* net_guest_connect(IoQueue& q, u32 guest, const NetConnectRequest& req) {
    NetState* s = state_of(q);
    if (!s || !s->pass_out) { KV_ERROR("net", "net_guest_connect: not from a guest's pass"); return nullptr; }
    NetConnectCmd k;
    if (!net_connect_cmd(req, &k, "net_guest_connect")) return nullptr;
    NetGuestConn* g = mem_new<NetGuestConn>();
    if (!g) { KV_ERROR("net", "net_guest_connect to %s: no memory for it", k.host); net_tls_config_free(k.tls); return nullptr; }
    g->net = s;
    g->guest = guest;
    net_conn_begin(*s, *s->pass_out, Handle{}, k, nullptr, s->pass_seams, g); // a failure at once is the state's
    // Begun after this pass served its connections: served in the next, at once. Nothing
    // else need wake the thread for it (a name the platform answers at once says nothing).
    net_give_work(*s, false);
    return g;
}

Handle net_listen(IoQueue& q, const NetListenRequest& req) {
    NetState* s = state_of(q);
    if (!s) { KV_ERROR("net", "net_listen: net is not attached to this queue"); return Handle{}; }
    char what[96];
    if (req.at.family != NetFamily::None) { char a[kNetAddrText]; net_addr_format(req.at, a, sizeof a); format(what, sizeof what, "listen %s", a); }
    else format(what, sizeof what, "listen port %u%s", req.port, req.scope == NetScope::Any ? ", any interface" : "");
    NetTlsConfig* tls = net_tls_copy(req.tls, true);
    if (!tls && (req.tls || net_tls_every_connection())) { KV_ERROR("net", "net_listen: no memory for its TLS settings"); return Handle{}; }
    Handle h = io_provider_begin(q, s->provider, what, IoPriority::Normal, req.user, req.owner);
    if (h.is_null()) { net_tls_config_free(tls); return h; }
    net_record_request(*s, h, what, 0.0);
    start_thread(*s);
    NetCmd c{};
    c.kind = NetCmdKind::Listen;
    c.h = h;
    c.owner = req.owner;
    NetListenCmd& k = c.listen;
    k.port = req.port;
    k.scope = req.scope;
    k.at = req.at;
    k.backlog = req.backlog;
    k.waiting = req.waiting;
    k.in_limit = req.in_limit ? req.in_limit : 256 * 1024;
    k.out_limit = req.out_limit ? req.out_limit : 256 * 1024;
    k.user = req.user;
    k.tls = tls;
    k.handshake_seconds = req.handshake_seconds;
    os_mutex_lock(&s->lock);
    s->inbox.push(c);
    os_mutex_unlock(&s->lock);
    ++s->requests;
    net_give_work(*s, true);
    return h;
}

bool net_listener_info(IoQueue& q, Handle listener, NetListenerInfo* out) {
    *out = NetListenerInfo{};
    NetState* s = state_of(q);
    NetListenSlot* slot = s && s->listen_pool ? s->listen_pool->get(listener) : nullptr;
    if (!slot) return false;
    const NetListen* l = slot->l;
    out->port = l->l.port;
    out->families = l->l.families;
    for (u32 i = 0; i < 2; ++i)
        if (l->l.families & (1u << i)) out->at[i] = net_addr_loopback(i ? NetFamily::V6 : NetFamily::V4, l->l.port);
    out->accepted = atomic_load(&l->accepted, MO_RELAXED);
    out->waiting = atomic_load(&l->untaken, MO_RELAXED);
    out->handshaking = atomic_load(&l->handshaking, MO_RELAXED);
    out->handshakes_failed = atomic_load(&l->handshakes_failed, MO_RELAXED);
    return true;
}

void net_close_listener(IoQueue& q, Handle listener) {
    if (NetState* s = state_of(q)) close_listener(*s, listener);
}

bool net_conn_info(IoQueue& q, Handle stream, NetConnInfo* out) {
    *out = NetConnInfo{};
    IoStream* st = io_stream_of(q, stream);
    if (!st || !io_stream_is(st, &kNetStreamOps)) return false;
    *out = ((const NetConn*)io_stream_user(st))->info;
    return true;
}

void net_set_nodelay(IoQueue& q, Handle stream, bool on) {
    NetState* s = state_of(q);
    IoStream* st = io_stream_of(q, stream);
    if (!s || !st || !io_stream_is(st, &kNetStreamOps)) return;
    NetCmd c{};
    c.kind = NetCmdKind::Nodelay;
    c.conn = (NetConn*)io_stream_user(st);
    c.on = on;
    os_mutex_lock(&s->lock);
    s->inbox.push(c);
    os_mutex_unlock(&s->lock);
    net_give_work(*s, true);
}

bool net_lookup_result(const IoCompletion& c, NetAddrs* out) {
    *out = NetAddrs{};
    if (c.status != IoStatus::Done || c.bytes.size != sizeof(NetAddrs) || !c.bytes.data) return false;
    memcpy(out, c.bytes.data, sizeof(NetAddrs));
    return true;
}

bool net_on_thread() { return t_net_thread; }
void net_mark_thread() { t_net_thread = true; }

void net_max(u64* at, u64 v) {
    u64 was = atomic_load(at, MO_RELAXED);
    while (v > was && !atomic_compare_exchange(at, &was, v, true, MO_RELAXED, MO_RELAXED)) {}
}

bool net_stats(const IoQueue& q, NetStats* out) {
    *out = NetStats{};
    NetState* s = state_of(q);
    if (!s) return false;
    out->thread = atomic_load(&s->stats_thread, MO_RELAXED) != 0;
    out->passes = atomic_load(&s->stats.passes, MO_RELAXED);
    out->sleeps = atomic_load(&s->stats.sleeps, MO_RELAXED);
    out->busy_seconds = (f64)atomic_load(&s->stats.busy_ns, MO_RELAXED) * 1e-9;
    out->main_wakes = atomic_load(&s->stats.main_wakes, MO_RELAXED);
    out->lookups = atomic_load(&s->stats.lookups, MO_RELAXED);
    out->lookups_failed = atomic_load(&s->stats.lookups_failed, MO_RELAXED);
    out->lookups_cancelled = atomic_load(&s->stats.lookups_cancelled, MO_RELAXED);
    out->lookups_waiting = atomic_load(&s->stats.lookups_waiting, MO_RELAXED);
    out->lookups_running = atomic_load(&s->stats.lookups_running, MO_RELAXED);
    out->connects = atomic_load(&s->stats.connects, MO_RELAXED);
    out->connects_failed = atomic_load(&s->stats.connects_failed, MO_RELAXED);
    out->conns_open = atomic_load(&s->stats.conns_open, MO_RELAXED);
    out->bytes_in = atomic_load(&s->stats.bytes_in, MO_RELAXED);
    out->bytes_out = atomic_load(&s->stats.bytes_out, MO_RELAXED);
    out->listeners = atomic_load(&s->stats.listeners, MO_RELAXED);
    out->accepted = atomic_load(&s->stats.accepted, MO_RELAXED);
    out->handshakes = atomic_load(&s->stats.handshakes, MO_RELAXED);
    out->handshake_seconds = (f64)atomic_load(&s->stats.handshake_ns, MO_RELAXED) * 1e-9;
    out->handshake_longest = (f64)atomic_load(&s->stats.handshake_longest_ns, MO_RELAXED) * 1e-9;
    out->longest_pass = (f64)atomic_load(&s->stats.longest_pass_ns, MO_RELAXED) * 1e-9;
    out->tls_steps = atomic_load(&s->stats.tls_steps, MO_RELAXED);
    out->tls_steps_elsewhere = atomic_load(&s->stats.tls_steps_elsewhere, MO_RELAXED);
    out->tls_contexts = atomic_load(&s->stats.tls_contexts, MO_RELAXED);
    out->handshake_thread = s->hs_started;
    out->hs_passes = atomic_load(&s->stats.hs_passes, MO_RELAXED);
    out->hs_busy_seconds = (f64)atomic_load(&s->stats.hs_busy_ns, MO_RELAXED) * 1e-9;
    out->hs_longest_pass = (f64)atomic_load(&s->stats.hs_longest_ns, MO_RELAXED) * 1e-9;
    out->handshakes_failed = atomic_load(&s->stats.handshakes_failed, MO_RELAXED);
    out->requests = s->requests;
    out->completed = s->completed;
    return true;
}

void net_set_seams(IoQueue& q, const NetSeams& seams) {
    NetState* s = state_of(q);
    if (!s) return;
    os_mutex_lock(&s->lock);
    s->seams = seams;
    os_mutex_unlock(&s->lock);
}

} // namespace kv
