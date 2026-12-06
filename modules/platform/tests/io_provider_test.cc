// A provider on the I/O queue, and streams (net slice 2, Q1 and Q2), proved with a backend
// written here: a thread of its own and no socket. Its requests complete onto owners' lists
// from that thread, are cancelled and drained as a task is, and hold their own count; a
// stream moves 64 MB each way, every byte checked, with neither queue past its limit. The
// stream test is the one the slice runs under --sanitize thread.
#include "korvid/platform/io_provider.h"
#include "korvid/platform/net.h"
#include "korvid/core/array.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/random.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

// What a request asks of the backend.
enum class Ask : u8 { Finish, Fail, Hold, Stream };

struct Asked {
    Handle      h;
    Ask         ask;
    u64         bytes;      // a stream's: what it sends the holder, and what it expects back
    bool        cancelled;
    const void* owner;      // the request's: its stream's too
};

struct Finished {
    Handle      h;
    IoStatus    status;
    i32         error;
    IoStream*   s;
    const void* owner;
};

// A stream the backend runs: it sends `bytes` of a pattern, then its end, and checks what
// the holder writes against another.
struct Run {
    IoStream* s;
    u64       sent, got, want;
    bool      ended;
    bool      bad;
    bool      waiting_room, waiting_out;
};

u8 pattern_in(u64 at)  { return (u8)(at ^ (at >> 8) ^ (at >> 17) ^ 0x5a); }
u8 pattern_out(u64 at) { return (u8)((at * 31) ^ (at >> 11)); }

struct Backend {
    IoQueue*    q = nullptr;
    u32         id = 0;
    OsThread    thread;
    OsMutex     lock;
    OsCond      cond;
    bool        started = false, stop = false, poked = false;
    Asked       asked[64];
    u32         asked_n = 0;
    Finished    done[64];
    u32         done_n = 0;
    Run         runs[8];       // the thread's alone
    u32         runs_n = 0;
    Asked       holding[64];   // Hold requests the thread keeps until cancelled
    u32         holding_n = 0;
    u32         pokes = 0;     // atomic
    u32         released = 0;  // atomic
    u32         gone_calls = 0;
    u32         in_limit = 4096, out_limit = 4096;
    IoStreamOps ops;
};

void poke(void* user, IoStream*) {
    Backend& b = *(Backend*)user;
    atomic_add_fetch(&b.pokes, 1u, MO_RELAXED);
    os_mutex_lock(&b.lock);
    b.poked = true;
    os_cond_signal(&b.cond);
    os_mutex_unlock(&b.lock);
}

int describe(void*, const IoStream*, char* out, u32 cap) { return format(out, cap, "test stream"); }

void post(Backend& b, const Finished& f) {
    os_mutex_lock(&b.lock);
    b.done[b.done_n++] = f;
    os_mutex_unlock(&b.lock);
    io_provider_wake(*b.q);
}

// One pass over a stream: what fits of the pattern in, what came out checked. True if
// anything moved. Sets what it waits for: room in `in` (or nothing more to send), bytes in `out`.
bool serve(Run& r) {
    io_stream_tend(r.s);
    bool moved = false;
    r.waiting_room = r.waiting_out = false;
    u8 buf[1500];
    while (r.sent < r.want) {
        u64 left = r.want - r.sent;
        u32 n = left < sizeof buf ? (u32)left : (u32)sizeof buf;
        u32 room = io_stream_in_room(r.s);
        if (n > room) n = room;
        if (!n) { r.waiting_room = io_stream_in_full(r.s); if (!r.waiting_room) continue; break; }
        for (u32 i = 0; i < n; ++i) buf[i] = pattern_in(r.sent + i);
        u32 took = io_stream_fill(r.s, buf, n);
        r.sent += took;
        moved = true;
    }
    if (r.sent == r.want && !r.ended) { io_stream_end(r.s); r.ended = true; moved = true; }
    if (r.sent == r.want) r.waiting_room = true;
    for (;;) {
        const u8* p;
        u32 n = io_stream_out_peek(r.s, &p);
        if (!n) { r.waiting_out = io_stream_out_idle(r.s); if (!r.waiting_out) continue; break; }
        for (u32 i = 0; i < n; ++i) if (p[i] != pattern_out(r.got + i)) r.bad = true;
        r.got += n;
        io_stream_out_consume(r.s, n);
        moved = true;
    }
    return moved;
}

void backend_main(void* arg) {
    Backend& b = *(Backend*)arg;
    for (;;) {
        Asked take[64];
        u32 take_n = 0;
        os_mutex_lock(&b.lock);
        bool idle = true;
        for (u32 i = 0; i < b.runs_n; ++i) if (!b.runs[i].waiting_room || !b.runs[i].waiting_out) idle = false;
        while (!b.stop && !b.poked && !b.asked_n && idle) os_cond_wait(&b.cond, &b.lock);
        b.poked = false;
        if (b.stop) { os_mutex_unlock(&b.lock); break; }
        memcpy(take, b.asked, sizeof(Asked) * b.asked_n);
        take_n = b.asked_n;
        b.asked_n = 0;
        os_mutex_unlock(&b.lock);
        for (u32 i = 0; i < take_n; ++i) {
            Asked& a = take[i];
            Finished f{a.h, IoStatus::Done, 0, nullptr, a.owner};
            if (a.cancelled) {
                // A cancel of one being held: it ends now.
                for (u32 k = 0; k < b.holding_n; ++k)
                    if (b.holding[k].h == a.h) { b.holding[k] = b.holding[--b.holding_n]; break; }
                f.status = IoStatus::Cancelled;
                f.error = Err::Cancelled;
            } else if (a.ask == Ask::Hold) { b.holding[b.holding_n++] = a; continue; }
            else if (a.ask == Ask::Fail) { f.status = IoStatus::Failed; f.error = Err::Refused; }
            else if (a.ask == Ask::Stream) {
                f.s = io_stream_make(b.in_limit, b.out_limit, &b.ops, &b, nullptr);
                Run r{};
                r.s = f.s;
                r.want = a.bytes;
                b.runs[b.runs_n++] = r;
            }
            post(b, f);
        }
        for (u32 i = 0; i < b.runs_n;) {
            Run& r = b.runs[i];
            serve(r);
            if (io_stream_holder(r.s) & kIoStreamClosed) {
                // What was written before the close is the backend's still: taken, then released.
                serve(r);
                io_stream_release(r.s);
                atomic_add_fetch(&b.released, 1u, MO_RELAXED);
                b.runs[i] = b.runs[--b.runs_n];
                continue;
            }
            ++i;
        }
    }
}

void pump(void* user, IoQueue& q) {
    Backend& b = *(Backend*)user;
    os_mutex_lock(&b.lock);
    Finished got[64];
    u32 n = b.done_n;
    memcpy(got, b.done, sizeof(Finished) * n);
    b.done_n = 0;
    os_mutex_unlock(&b.lock);
    for (u32 i = 0; i < n; ++i) {
        IoCompletion c{};
        c.request = got[i].h;
        c.status = got[i].status;
        c.error = got[i].error;
        if (got[i].s) c.made = io_stream_adopt(q, got[i].s, got[i].owner);
        if (!io_provider_complete(q, c) && !c.made.is_null()) q.close(c.made);
    }
}

bool cancel(void* user, Handle h) {
    Backend& b = *(Backend*)user;
    os_mutex_lock(&b.lock);
    Asked a{h, Ask::Hold, 0, true, nullptr};
    b.asked[b.asked_n++] = a;
    os_cond_signal(&b.cond);
    os_mutex_unlock(&b.lock);
    return true;
}

void owner_gone(void* user, const void*) { ++((Backend*)user)->gone_calls; }

void stop(void* user) {
    Backend& b = *(Backend*)user;
    if (!b.started) return;
    os_mutex_lock(&b.lock);
    b.stop = true;
    os_cond_signal(&b.cond);
    os_mutex_unlock(&b.lock);
    os_thread_join(&b.thread);
    b.started = false;
    // Its streams, and what finished and was never pumped: on the holder's thread now.
    for (u32 i = 0; i < b.runs_n; ++i) io_stream_release(b.runs[i].s);
    b.runs_n = 0;
    for (u32 i = 0; i < b.done_n; ++i) if (b.done[i].s) io_stream_release(b.done[i].s);
    b.done_n = 0;
}

bool open(Backend& b, IoQueue& q, u32 requests = 16) {
    b.q = &q;
    os_mutex_init(&b.lock);
    os_cond_init(&b.cond);
    b.ops.poke = poke;
    b.ops.describe = describe;
    IoProvider p;
    p.name = "test";
    p.user = &b;
    p.requests = requests;
    p.pump = pump;
    p.cancel = cancel;
    p.owner_gone = owner_gone;
    p.stop = stop;
    b.id = io_provider_add(q, p);
    b.started = b.id && os_thread_start(&b.thread, backend_main, &b, "test");
    return b.started;
}

void close_backend(Backend& b) {
    os_cond_destroy(&b.cond);
    os_mutex_destroy(&b.lock);
}

Handle ask(Backend& b, IoQueue& q, Ask what, u64 user, const void* owner = nullptr, u64 bytes = 0) {
    Handle h = io_provider_begin(q, b.id, what == Ask::Stream ? "stream" : "ask", IoPriority::Normal, user, owner);
    if (h.is_null()) return h;
    os_mutex_lock(&b.lock);
    Asked a{h, what, bytes, false, owner};
    b.asked[b.asked_n++] = a;
    os_cond_signal(&b.cond);
    os_mutex_unlock(&b.lock);
    return h;
}

void pump_until_done(IoQueue& q, const void* owner, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while ((owner ? q.pending(owner) : q.pending()) && time_now() < end) { q.pump(); time_sleep(0.0005); }
    q.pump();
}

} // namespace

void test_io_provider(TestCtx& c) {
    c.begin("io provider");
    // Requests begun, finished on the backend's thread, completed onto owners' lists.
    {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 2, IoBackend::Sync));
        Backend b;
        KV_CHECK(c, open(b, q, 4));
        KV_CHECK(c, q.capacity() == 2 + 4);
        int mine = 0, theirs = 0;
        Handle h1 = ask(b, q, Ask::Finish, 1, &mine);
        Handle h2 = ask(b, q, Ask::Fail, 2, &theirs);
        Handle h3 = ask(b, q, Ask::Hold, 3, &mine);
        Handle h4 = ask(b, q, Ask::Finish, 4);
        KV_CHECK(c, !h1.is_null() && !h2.is_null() && !h3.is_null() && !h4.is_null());
        KV_CHECK(c, ask(b, q, Ask::Finish, 5).is_null()); // its own four, and no more
        KV_CHECK(c, q.pending() == 4 && q.pending(&mine) == 2 && q.is_pending(h1));
        // The queue's own requests are not refused by the provider's: two reads go.
        LocalPath dir;
        KV_CHECK(c, io_make_temp_dir("kv-io-provider", dir));
        char path[400];
        format(path, sizeof path, "%s/a.txt", dir.c_str());
        KV_CHECK(c, io_write_file(path, "abc", 3));
        IoRequest r; r.path = path;
        Handle f1 = q.read_file(r), f2 = q.read_file(r);
        KV_CHECK(c, !f1.is_null() && !f2.is_null());
        KV_CHECK(c, q.read_file(r).is_null()); // the queue's two are taken
        f64 end = time_now() + 5.0;
        while ((q.pending(&mine) > 1 || q.pending(&theirs) || q.completions().len < 3) && time_now() < end) { q.pump(); time_sleep(0.0005); }
        KV_CHECK(c, q.completions(&mine).len == 1 && q.completions(&mine)[0].request == h1 && q.completions(&mine)[0].status == IoStatus::Done);
        KV_CHECK(c, q.completions(&mine)[0].user == 1 && q.completions(&mine)[0].owner == &mine);
        KV_CHECK(c, q.completions(&theirs).len == 1 && q.completions(&theirs)[0].status == IoStatus::Failed &&
                    q.completions(&theirs)[0].error == Err::Refused);
        IoCompletion got;
        KV_CHECK(c, q.take(h4, &got) && got.status == IoStatus::Done && got.made.is_null());
        KV_CHECK(c, q.take(f1, &got) && got.status == IoStatus::Done); got.bytes.free();
        KV_CHECK(c, q.take(f2, &got)); got.bytes.free();
        // A slot came free: the provider begins again.
        Handle h5 = ask(b, q, Ask::Finish, 5);
        KV_CHECK(c, !h5.is_null());
        // A held one completes when cancelled, as Cancelled, and only then.
        KV_CHECK(c, q.is_pending(h3) && q.cancel(h3));
        pump_until_done(q, &mine);
        KV_CHECK(c, q.take(h3, &got) && got.status == IoStatus::Cancelled && got.error == Err::Cancelled);
        KV_CHECK(c, q.reap(h1) && q.reap(h2));
        pump_until_done(q, nullptr);
        KV_CHECK(c, q.take(h5, nullptr));
        KV_CHECK(c, q.pending() == 0 && q.completed_count() == 0);
        q.free();
        close_backend(b);
        io_remove_tree(dir.c_str());
    }
    // drain(owner): what is held is cancelled and waited out, and the owner's stream closed;
    // another owner's is not touched. owner_gone is called.
    {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 8, IoBackend::Sync));
        Backend b;
        KV_CHECK(c, open(b, q));
        int a = 0, other = 0;
        Handle held = ask(b, q, Ask::Hold, 1, &a);
        Handle done = ask(b, q, Ask::Finish, 2, &a);
        Handle st = ask(b, q, Ask::Stream, 3, &a, 0);
        Handle kept = ask(b, q, Ask::Hold, 4, &other);
        f64 end = time_now() + 5.0;
        while (q.completions(&a).len < 2 && time_now() < end) { q.pump(); time_sleep(0.0005); }
        KV_CHECK(c, !held.is_null() && !done.is_null() && !st.is_null());
        IoCompletion sc;
        KV_CHECK(c, q.take(st, &sc) && sc.status == IoStatus::Done && !sc.made.is_null());
        IoStreamInfo info;
        KV_CHECK(c, q.stream_info(sc.made, &info) && info.open && info.in_limit == 4096);
        u32 before = b.gone_calls;
        q.drain(&a);
        KV_CHECK(c, b.gone_calls == before + 1);
        KV_CHECK(c, q.pending(&a) == 0 && q.completions(&a).len == 0 && !q.is_pending(held));
        // The owner's stream is closed: its handle is stale.
        KV_CHECK(c, !q.stream_info(sc.made, &info) && q.read(sc.made, nullptr, 0) == -1 && !q.write(sc.made, "x", 1));
        q.close(sc.made); // a second close of a stale handle does nothing
        KV_CHECK(c, q.is_pending(kept) && q.pending(&other) == 1);
        // Removed: what it still had out completes Cancelled.
        io_provider_remove(q, b.id);
        q.pump();
        IoCompletion kc;
        KV_CHECK(c, q.take(kept, &kc) && kc.status == IoStatus::Cancelled);
        KV_CHECK(c, q.pending() == 0 && q.capacity() == 8);
        q.free();
        close_backend(b);
    }
    // A stream's made handle, dropped with its completion, is closed: the backend releases
    // it. And free() with a stream and a held request out leaves nothing behind.
    {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 8, IoBackend::Sync));
        Backend b;
        KV_CHECK(c, open(b, q));
        Handle st = ask(b, q, Ask::Stream, 1, nullptr, 10);
        pump_until_done(q, nullptr);
        KV_CHECK(c, q.take(st, nullptr));
        f64 end = time_now() + 5.0;
        while (atomic_load(&b.released, MO_RELAXED) < 1 && time_now() < end) time_sleep(0.001);
        KV_CHECK(c, atomic_load(&b.released, MO_RELAXED) == 1);
        Handle st2 = ask(b, q, Ask::Stream, 2, nullptr, 1u << 20);
        ask(b, q, Ask::Hold, 3);
        f64 until = time_now() + 5.0;
        while (q.is_pending(st2) && time_now() < until) { q.pump(); time_sleep(0.0005); }
        IoCompletion sc;
        KV_CHECK(c, q.take(st2, &sc) && !sc.made.is_null());
        q.free(); // the stream's holder and backend both let go; ASan says whether all went
        close_backend(b);
    }
}

void test_io_stream(TestCtx& c) {
    c.begin("io stream");
    // 64 MB each way through queues of 4 KiB and 16 KiB, every byte checked, writes in
    // random pieces, the backend on its own thread. Then the end both ways. And again with
    // limits of 1 MiB, the holder sometimes not reading for a while and writing pieces of up
    // to 60 KiB: both queues grow from 4 KiB as the two threads use them (Decided 6).
    struct Limits { u32 in, out, piece; bool lazy; };
    const Limits runs[] = {{4096, 16384, 6000, false}, {1u << 20, 1u << 20, 60000, true}};
    for (const Limits& lim : runs) {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 8, IoBackend::Sync));
        Backend b;
        b.in_limit = lim.in;
        b.out_limit = lim.out;
        KV_CHECK(c, open(b, q));
        const u64 total = 64ull << 20;
        Handle req = ask(b, q, Ask::Stream, 1, nullptr, total);
        pump_until_done(q, nullptr);
        IoCompletion done;
        KV_CHECK(c, q.take(req, &done) && done.status == IoStatus::Done);
        Handle s = done.made;
        Rng rng = Rng::seeded(7);
        u64 wrote = 0, read = 0;
        bool bad = false, end = false;
        static u8 buf[65536];
        u32 refusals = 0;
        IoStreamInfo info;
        KV_CHECK(c, q.stream_info(s, &info) && info.in_cap >= (lim.in < 4096 ? lim.in : 4096) && info.out_cap == 4096); // `in` may have grown already: the backend fills at once
        f64 until = time_now() + 120.0;
        while ((!end || wrote < total) && time_now() < until) {
            if (wrote < total) {
                u32 n = 1 + rng.next() % lim.piece;
                if (n > total - wrote) n = (u32)(total - wrote);
                u32 room = q.room(s);
                if (n > room && rng.next() % 4) n = room; // mostly what fits; sometimes too much, to be refused
                if (n) {
                    for (u32 i = 0; i < n; ++i) buf[i] = pattern_out(wrote + i);
                    if (q.write(s, buf, n)) wrote += n; else ++refusals;
                }
            }
            if (lim.lazy && rng.next() % 4) { time_sleep(0.00005); continue; } // not reading, for a while: `in` fills
            for (;;) {
                i32 k = q.read(s, buf, 1 + rng.next() % 8192);
                if (k < 0) { end = true; break; }
                if (k == 0) break;
                for (i32 i = 0; i < k; ++i) if (buf[i] != pattern_in(read + i)) bad = true;
                read += (u64)k;
            }
        }
        KV_CHECK(c, !bad && read == total && wrote == total && end);
        KV_CHECK(c, q.stream_info(s, &info));
        KV_CHECK(c, info.ended && !info.closed && info.open && info.bytes_in == total);
        KV_CHECK(c, info.in_high <= lim.in && info.out_high <= lim.out && info.in_high > 0 && info.out_high > 0);
        KV_CHECK(c, info.in_cap <= lim.in && info.out_cap <= lim.out);
        if (lim.lazy) {
            KV_CHECK(c, info.in_cap > 4096 && info.out_cap > 4096); // both grew
            KV_INFO("test", "io stream: grown to in %u, out %u (high %u, %u) of %u; %u writes refused on the way", info.in_cap, info.out_cap,
                    info.in_high, info.out_high, lim.in, refusals);
        }
        KV_CHECK(c, info.refused == refusals);
        // Still takes writes after the far end's end; over once this end says its own.
        KV_CHECK(c, q.write(s, buf, 0));
        q.shut_write(s);
        KV_CHECK(c, q.stream_info(s, &info) && info.closed && !info.open && info.error == 0);
        KV_CHECK(c, !q.write(s, buf, 1) && q.room(s) == 0);
        f64 wait = time_now() + 10.0;
        while (q.unsent(s) && time_now() < wait) time_sleep(0.001);
        KV_CHECK(c, q.unsent(s) == 0 && q.stream_info(s, &info) && info.bytes_out == total);
        q.close(s);
        wait = time_now() + 5.0;
        while (atomic_load(&b.released, MO_RELAXED) < 1 && time_now() < wait) time_sleep(0.001);
        KV_CHECK(c, atomic_load(&b.released, MO_RELAXED) == 1);
        // The pokes: far fewer than the writes and reads, since only a side that waits is told.
        KV_CHECK(c, atomic_load(&b.pokes, MO_RELAXED) > 0);
        q.free();
        close_backend(b);
    }
    // A write is all or nothing, refused past the limit; a failure reads -1 at once.
    {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 8, IoBackend::Sync));
        Backend b;
        b.in_limit = 64;
        b.out_limit = 100;
        IoStreamOps ops;
        b.ops = ops; // no poke: this backend never runs the stream
        IoStream* raw = io_stream_make(64, 100, &b.ops, &b, nullptr);
        KV_CHECK(c, raw != nullptr);
        Handle s = io_stream_adopt(q, raw, nullptr);
        u8 big[101] = {};
        KV_CHECK(c, !q.write(s, big, 101) && q.unsent(s) == 0 && q.room(s) == 100);
        KV_CHECK(c, q.write(s, big, 60) && q.room(s) == 40 && !q.write(s, big, 41) && q.write(s, big, 40) && q.room(s) == 0);
        IoStreamInfo info;
        KV_CHECK(c, q.stream_info(s, &info) && info.refused == 2 && info.out_queued == 100);
        bool empty = false;
        KV_CHECK(c, io_stream_fill(raw, "hello", 5, &empty) == 5 && empty);
        KV_CHECK(c, io_stream_fill(raw, "!", 1, &empty) == 1 && !empty);
        io_stream_fail(raw, Err::Reset);
        u8 got[8];
        KV_CHECK(c, q.read(s, got, sizeof got) == -1 && !q.write(s, "x", 1));
        KV_CHECK(c, q.stream_info(s, &info) && info.closed && info.error == Err::Reset);
        io_stream_release(raw); // the backend first: the holder's handle stays until it closes
        KV_CHECK(c, q.read(s, got, sizeof got) == -1 && q.stream_info(s, &info) && info.error == Err::Reset);
        q.close(s);
        KV_CHECK(c, !q.stream_info(s, &info));
        q.free();
    }
    // A failure in order (net slice 3): what was queued is read first, then -1 and the error;
    // writes are refused from the failure on; a failure after it changes nothing.
    {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 8, IoBackend::Sync));
        Backend b;
        IoStreamOps ops;
        b.ops = ops;
        IoStream* raw = io_stream_make(64, 100, &b.ops, &b, nullptr);
        Handle s = io_stream_adopt(q, raw, nullptr);
        bool empty = false;
        KV_CHECK(c, io_stream_fill(raw, "hello", 5, &empty) == 5);
        io_stream_fail_in_order(raw, Err::TlsTruncated);
        io_stream_fail(raw, Err::Reset);
        IoStreamInfo info;
        KV_CHECK(c, q.stream_info(s, &info) && info.closed && info.error == Err::TlsTruncated && info.in_queued == 5); // the first error stays
        KV_CHECK(c, !q.write(s, "x", 1) && q.room(s) == 0);
        u8 got[8];
        KV_CHECK(c, q.read(s, got, sizeof got) == -1); // the later io_stream_fail is at once
        io_stream_release(raw);
        q.close(s);

        raw = io_stream_make(64, 100, &b.ops, &b, nullptr);
        s = io_stream_adopt(q, raw, nullptr);
        KV_CHECK(c, io_stream_fill(raw, "hello", 5, &empty) == 5);
        io_stream_fail_in_order(raw, Err::TlsTruncated);
        KV_CHECK(c, q.read(s, got, sizeof got) == 5 && !memcmp(got, "hello", 5));
        KV_CHECK(c, q.read(s, got, sizeof got) == -1);
        KV_CHECK(c, q.stream_info(s, &info) && info.closed && info.error == Err::TlsTruncated && !info.ended);
        io_stream_release(raw);
        KV_CHECK(c, q.stream_info(s, &info) && info.error == Err::TlsTruncated); // the release does not change it
        q.close(s);
        q.free();
    }
    // A lend (net slice 4, Decided 15): the ways lent are the borrower's, by pointer; the
    // handle's read says 0 and its write false; the backend's moves wake the borrower; a
    // second lend and a splice are refused; the handle's close reaches the borrower, whose
    // reference keeps the stream; the lend's end gives the ways back.
    {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 8, IoBackend::Sync));
        Backend b;
        IoStreamOps ops;
        b.ops = ops;
        IoStream* raw = io_stream_make(64, 100, &b.ops, &b, nullptr);
        Handle s = io_stream_adopt(q, raw, nullptr);
        static u32 wakes;
        wakes = 0;
        auto wake = [](void* user) { atomic_add_fetch((u32*)user, 1u, MO_RELAXED); };
        IoStream* l = io_stream_lend(q, s, kIoLendRead | kIoLendWrite, wake, &wakes);
        KV_CHECK(c, l == raw);
        KV_CHECK(c, io_stream_lend(q, s, kIoLendRead, wake, &wakes) == nullptr); // once
        IoSpliceRequest sp;
        sp.from = s;
        sp.to = s;
        KV_CHECK(c, q.splice(sp).is_null());
        KV_CHECK(c, io_stream_fill(raw, "hello", 5) == 5 && atomic_load(&wakes, MO_RELAXED) == 1);
        u8 got[8];
        KV_CHECK(c, q.read(s, got, sizeof got) == 0 && !q.write(s, "x", 1) && q.room(s) == 0);
        q.shut_write(s); // the borrower's to say
        KV_CHECK(c, !(io_stream_holder(raw) & kIoStreamShut));
        KV_CHECK(c, io_stream_hold_read(l, got, sizeof got) == 5 && !memcmp(got, "hello", 5));
        KV_CHECK(c, io_stream_hold_write(l, "abc", 3));
        const u8* d = nullptr;
        KV_CHECK(c, io_stream_out_peek(raw, &d) == 3);
        io_stream_out_consume(raw, 3);
        KV_CHECK(c, atomic_load(&wakes, MO_RELAXED) == 2);
        IoStreamInfo info;
        KV_CHECK(c, q.stream_info(s, &info) && info.bytes_in == 5 && info.bytes_out == 3); // still answers
        io_stream_lend_end(l);
        KV_CHECK(c, io_stream_fill(raw, "!", 1) == 1 && atomic_load(&wakes, MO_RELAXED) == 2); // no wake once given back
        KV_CHECK(c, q.read(s, got, sizeof got) == 1 && q.write(s, "y", 1));
        // Lent one way: the other is the handle's still.
        l = io_stream_lend(q, s, kIoLendWrite, wake, &wakes);
        KV_CHECK(c, l == raw && !q.write(s, "z", 1));
        KV_CHECK(c, io_stream_fill(raw, "?", 1) == 1 && q.read(s, got, sizeof got) == 1 && got[0] == '?');
        // The handle's close: the borrower woken, its reference keeping the stream.
        q.close(s);
        KV_CHECK(c, (io_stream_holder(l) & kIoStreamClosed) && atomic_load(&wakes, MO_RELAXED) == 4);
        KV_CHECK(c, !q.stream_info(s, &info));
        io_stream_release(raw);
        io_stream_lend_end(l); // the last reference: freed here
        q.free();
    }
}

void test_net_wait_many(TestCtx& c) {
    c.begin("net wait many");
    NetListener l;
    KV_CHECK(c, l.open(0));
    NetSocket a[3], b[3];
    for (u32 i = 0; i < 3; ++i) {
        KV_CHECK(c, net_connect_local_now(l.port, &a[i], 2.0));
        Handle fd = l.accept(2.0);
        KV_CHECK(c, os_handle_open(fd));
        b[i].adopt(fd);
    }
    NetWaker w;
    KV_CHECK(c, w.open());
    NetWaitItem items[4];
    for (u32 i = 0; i < 3; ++i) items[i].fd = b[i].fd;
    items[3].fd = Handle{}; // passed over
    // Nothing yet: the time ends it.
    bool woken = true;
    f64 t0 = time_now();
    KV_CHECK(c, net_wait_many(items, 4, &w, 0.05, &woken) == 0 && !woken && time_now() - t0 >= 0.04);
    // One socket with bytes: it alone is readable.
    KV_CHECK(c, a[1].write_now("x", 1, 2.0));
    KV_CHECK(c, net_wait_many(items, 4, &w, 2.0, &woken) == 1 && items[1].got == kNetReadable && !items[0].got && !items[2].got && !items[3].got);
    // Wanting to write: every socket has room.
    for (u32 i = 0; i < 3; ++i) items[i].want_write = true;
    KV_CHECK(c, net_wait_many(items, 4, &w, 2.0) == 3 && items[0].got == kNetWritable && items[1].got == (kNetReadable | kNetWritable));
    for (u32 i = 0; i < 3; ++i) items[i].want_write = false;
    u8 one;
    KV_CHECK(c, b[1].read(&one, 1) == 1);
    // The waker, from here before the wait: one wake.
    w.wake();
    w.wake();
    KV_CHECK(c, net_wait_many(items, 4, &w, 2.0, &woken) == 0 && woken);
    KV_CHECK(c, net_wait_many(items, 4, &w, 0.01, &woken) == 0 && !woken);
    // A peer's end is readable.
    a[2].close();
    KV_CHECK(c, net_wait_many(items, 4, &w, 2.0) == 1 && items[2].got == kNetReadable);
    // Many: 200 items, the last one with bytes.
    {
        Array<NetWaitItem> many;
        for (u32 i = 0; i < 200; ++i) { NetWaitItem it; it.fd = i % 2 ? b[0].fd : Handle{}; many.push(it); }
        many[199].fd = b[1].fd;
        KV_CHECK(c, a[1].write_now("y", 1, 2.0));
        KV_CHECK(c, net_wait_many(many.data, many.len, nullptr, 2.0) == 1 && many[199].got == kNetReadable);
        // The same with the waker, and a socket named a hundred times: each naming is told.
        KV_CHECK(c, net_wait_many(many.data, many.len, &w, 2.0) == 1 && many[199].got == kNetReadable);
        KV_CHECK(c, a[0].write_now("z", 1, 2.0));
        i32 found = 0;
        for (f64 until = time_now() + 2.0; found != 100 && time_now() < until;) found = net_wait_many(many.data, many.len, &w, 0.05);
        KV_CHECK(c, found == 100 && many[1].got == kNetReadable && many[197].got == kNetReadable && !many[0].got && many[199].got == kNetReadable);
        many.free();
        KV_CHECK(c, b[1].read(&one, 1) == 1);
    }
    // A socket closed with bytes unread, found by a wait and never read: what was found of it
    // is not said of the socket opened next, whatever number the OS gives that one.
    KV_CHECK(c, net_wait_many(items, 4, &w, 2.0) >= 1 && (items[0].got & kNetReadable));
    for (u32 round = 0; round < 8; ++round) {
        a[0].close();
        b[0].close();
        KV_CHECK(c, net_connect_local_now(l.port, &a[0], 2.0));
        Handle fd = l.accept(2.0);
        KV_CHECK(c, os_handle_open(fd));
        b[0].adopt(fd);
        items[0].fd = b[0].fd;
        items[2].want_read = false; // its peer's end stays readable
        KV_CHECK(c, net_wait_many(items, 4, &w, 0.02, &woken) == 0 && !items[0].got && !woken);
        KV_CHECK(c, a[0].write_now("q", 1, 2.0));
        KV_CHECK(c, net_wait_many(items, 4, &w, 2.0) == 1 && items[0].got == kNetReadable);
    }
    for (u32 i = 0; i < 3; ++i) { a[i].close(); b[i].close(); }
    w.close();
    l.close();
}
