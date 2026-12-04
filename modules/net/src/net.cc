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

namespace {

void lookup_answered(void* user) { net_give_work(*(NetState*)user, false); }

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
    NetAddr literal;
    if (net_addr_parse(l.host.c_str(), &literal, 0)) {
        l.ascii.set(l.host.c_str()); // an address: the platform answers it, or refuses one with a port
    } else {
        const char* why = nullptr;
        i32 err = 0;
        if (!idna_to_ascii(l.host.c_str(), l.ascii, &why, &err)) {
            KV_WARN("net", "lookup of '%s': %s", l.host.c_str(), why ? why : os_error_text(err));
            done_lookup(s, out, l, err ? err : (i32)Err::Invalid, nullptr);
            return;
        }
    }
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

// localhost, or a name under it: answered by the platform, never by a resolver or a seam.
bool is_localhost(const char* name) {
    usize n = strlen(name);
    if (n && name[n - 1] == '.') --n;
    const char* tail = "localhost";
    if (n < 9 || strncmp(name + n - 9, tail, 9) != 0) return false;
    return n == 9 || name[n - 10] == '.';
}

void lookup_start(NetState& s, Array<NetDone>& out, NetLookup& l, const NetSeams& seams) {
    NetAddr literal;
    bool platform_answers = net_addr_parse(l.ascii.c_str(), &literal, 0) || is_localhost(l.ascii.c_str());
    if (seams.answer && !platform_answers) {
        f64 after = 0.0;
        l.seam = true;
        l.seam_err = seams.answer(seams.user, l.ascii.c_str(), l.port, l.only, &l.seam_out, &after);
        l.ready_at = now() + (after > 0.0 ? after : 0.0);
        s.running.push(l);
        return;
    }
    i32 err = 0;
    l.job = net_lookup_start(l.ascii.c_str(), l.port, l.only, lookup_answered, &s, &err);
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
    if (s.items.len == s.conns.len)
        for (u32 i = 0; i < s.items.len; ++i) { s.conns[i]->ready |= s.items[i].got; s.items[i].got = 0; }
    for (NetCmd& c : cmds) {
        if (c.kind == NetCmdKind::Lookup) lookup_begin(s, out, c.lookup);
        else if (c.kind == NetCmdKind::Connect) net_conn_begin(s, out, c.h, c.connect, c.owner);
        else if (c.kind == NetCmdKind::Nodelay) net_conn_nodelay(s, c.conn, c.on);
        else if (c.kind == NetCmdKind::Cancel) { if (!net_conn_cancel(s, out, c.h)) lookup_cancel(s, out, c.h); }
    }
    cmds.clear();
    f64 t = now();
    net_conns_serve(s, out, t, !s.threaded);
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
    *wait_until = until;
    net_conns_items(s);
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

void thread_main(void* arg) {
    NetState& s = *(NetState*)arg;
    io_warn_blocking_on_thread("net"); // one slow call here stalls every connection
    for (;;) {
        f64 t0 = now();
        f64 until = -1.0;
        pass(s, &until);
        f64 t1 = now();
        atomic_store(&s.stats.busy_ns, atomic_load(&s.stats.busy_ns, MO_RELAXED) + (u64)((t1 - t0) * 1e9), MO_RELAXED);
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

// ---- The provider --------------------------------------------------------------------------

void provider_pump(void* user, IoQueue& q) {
    NetState& s = *(NetState*)user;
    if (!s.threaded) { f64 until; pass(s, &until); }
    if (!atomic_load(&s.outbox_count, MO_ACQUIRE)) return; // nothing finished: one atomic read
    Array<NetDone>& got = s.collected;
    os_mutex_lock(&s.lock);
    swap_lists(got, s.outbox);
    atomic_store(&s.outbox_count, 0u, MO_RELAXED);
    os_mutex_unlock(&s.lock);
    for (NetDone& d : got) {
        IoCompletion c{};
        c.request = d.h;
        c.status = d.status;
        c.error = d.error;
        c.bytes = d.bytes;
        if (d.made) c.made = io_stream_adopt(q, d.made, d.owner);
        if (io_provider_complete(q, c)) ++s.completed;
        else { // no longer out: io_provider_remove completed it
            if (c.bytes.data) c.bytes.free();
            if (!c.made.is_null()) q.close(c.made);
        }
    }
    got.clear();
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

void provider_owner_gone(void*, const void*) {} // nothing is held for an owner yet: streams and listeners come with M3 and M5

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
    for (NetCmd& c : s->inbox) if (c.kind == NetCmdKind::Lookup) free_lookup(c.lookup);
    // Every connection's socket closed and its stream released (a stream in the outbox,
    // never adopted, is a connection's too: it goes with it).
    net_conns_stop(*s);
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
    NetState* s = new (mem_alloc(sizeof(NetState))) NetState{};
    s->q = &q;
    s->storage = storage;
    s->max_conns = max_conns ? max_conns : 64;
    s->threaded = b != NetBackend::Inline;
    s->inbox.alloc = s->taken.alloc = s->outbox.alloc = s->finished.alloc = s->collected.alloc = storage;
    s->waiting.alloc = s->running.alloc = storage;
    s->conns.alloc = storage;
    s->items.alloc = storage;
    os_mutex_init(&s->lock);
    IoProvider p;
    p.name = "net";
    p.user = s;
    p.requests = s->max_conns + 64; // connections and listeners, and the requests about them
    p.pump = provider_pump;
    p.cancel = provider_cancel;
    p.owner_gone = provider_owner_gone;
    p.stop = provider_stop;
    s->provider = io_provider_add(q, p);
    if (!s->provider) {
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

Handle net_connect(IoQueue& q, const NetConnectRequest& req) {
    NetState* s = state_of(q);
    if (!s) { KV_ERROR("net", "net_connect: net is not attached to this queue"); return Handle{}; }
    NetCmd c{};
    c.kind = NetCmdKind::Connect;
    c.owner = req.owner;
    NetConnectCmd& k = c.connect;
    if (req.to.family != NetFamily::None) {
        k.to = req.to;
        if (!k.to.port) k.to.port = req.port;
        net_addr_format(k.to, k.host, sizeof k.host, false);
    } else if (req.host && net_addr_parse(req.host, &k.to, req.port)) {
        format(k.host, sizeof k.host, "%s", req.host);
    } else {
        KV_ERROR("net", "net_connect: %s%s%s: an address, for now (a name comes with net slice 2's milestone 4)",
                 req.host ? "'" : "", req.host ? req.host : "no host", req.host ? "'" : "");
        return Handle{};
    }
    if (!k.to.port) { KV_ERROR("net", "net_connect to %s: no port", k.host); return Handle{}; }
    char what[320];
    format(what, sizeof what, "connect %s", k.host);
    Handle h = io_provider_begin(q, s->provider, what, req.priority, req.user, req.owner);
    if (h.is_null()) return h;
    start_thread(*s);
    c.h = h;
    k.deadline = now() + (req.seconds > 0.0 ? req.seconds : 0.0);
    k.in_limit = req.in_limit ? req.in_limit : 256 * 1024;
    k.out_limit = req.out_limit ? req.out_limit : 256 * 1024;
    k.nodelay = req.nodelay;
    os_mutex_lock(&s->lock);
    s->inbox.push(c);
    os_mutex_unlock(&s->lock);
    ++s->requests;
    net_give_work(*s, true);
    return h;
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
