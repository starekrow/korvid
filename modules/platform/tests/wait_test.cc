// platform_wait and platform_wake with no window (docs/PRDs/Engine-Slice-12-PRD.md, KR26):
// a wake before the wait ends it at once, a wait with nothing to end it lasts its time,
// and a wake from another thread ends it about when it is sent. Each counted. A socket
// given to watch wakes it when something arrives, again while that is unread, and no more
// once it is forgotten.
#include "korvid/core/path.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/platform/net.h"
#include "korvid/platform/process.h"
#include "korvid/core/format.h"
#include "korvid/core/atomic.h"
#include "../src/platform_state.h"
#include "../src/os_handle_table.h"
#include "../src/wake_watch.h"
#include "../src/dispatch.h"
#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

// Whether a wake is waiting for the next platform_wait (the watching thread has fired),
// without taking it.
bool wake_seen(kv::Engine& e) {
    kv::PlatformState* s = kv::engine_module_state_as<kv::PlatformState>(e, "platform");
    return s && kv::atomic_load(&s->woken, kv::MO_ACQUIRE) != 0;
}

using namespace kv;

struct Waker { Engine* e; f64 after; f64 sent; };

void wake_later(void* arg) {
    Waker& w = *(Waker*)arg;
    time_sleep(w.after);
    w.sent = time_now();
    platform_wake(*w.e);
}

// A window's wait, as a test has one: an event the waiter's wake sets. Under it the watch
// thread polls the dispatcher's inner epoll (or, with no dispatcher, holds the handles), as
// under platform_hid's.
struct FakeWindow {
    kv::OsEvent ev;
    static int wait(void* user, kv::f64 seconds) { kv::os_event_wait(&((FakeWindow*)user)->ev, seconds); return 0; }
    static void wake(void* user) { kv::os_event_set(&((FakeWindow*)user)->ev); }
    kv::PlatformWaiter waiter() { kv::PlatformWaiter w; w.wait = wait; w.wake = wake; w.user = this; return w; }
};

} // namespace

void test_wait(kv::TestCtx& c) {
    using namespace kv;
    c.begin("platform wait");
    const ModuleDesc* const list[] = {&platform_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));

    // A wake that came first: the wait ends without waiting, and takes it.
    platform_wake(e);
    f64 t0 = time_now();
    KV_CHECK(c, platform_wait(e, 1.0) == PlatformWoken::Wake && time_now() - t0 < 0.1);
    // Taken: the next wait lasts its time.
    t0 = time_now();
    KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
    f64 took = time_now() - t0;
    KV_CHECK(c, took >= 0.049 && took < 0.5);
    // No time: no wait, and a wake stays for the next.
    platform_wake(e);
    KV_CHECK(c, platform_wait(e, 0.0) == PlatformWoken::Time);
    KV_CHECK(c, platform_wait(e, 1.0) == PlatformWoken::Wake);

    // From another thread, mid-wait.
    Waker w{&e, 0.05, 0.0};
    OsThread th;
    KV_CHECK(c, os_thread_start(&th, wake_later, &w, "test"));
    t0 = time_now();
    PlatformWoken why = platform_wait(e, 5.0);
    f64 woke = time_now();
    os_thread_join(&th);
    KV_CHECK(c, why == PlatformWoken::Wake && woke - t0 < 2.0 && woke >= w.sent);
    KV_INFO("test", "a wake from another thread ended the wait %.3f ms after it was sent", (woke - w.sent) * 1e3);

    PlatformWaits n = platform_waits(e);
    KV_CHECK(c, n.waits == 4 && n.woken == 3 && n.timed == 1 && n.window == 0);

    // A socket given to watch (PlatformWatch): what arrives on it ends the wait.
    {
        NetListener l;
        NetSocket client, server;
        KV_CHECK(c, l.open(0) && net_connect_local(l.port, &client));
        for (u32 i = 0; i < 200 && !os_handle_open(server.fd); ++i) {
            Handle fd = l.accept();
            if (os_handle_open(fd)) server.adopt(fd); else time_sleep(0.005);
        }
        KV_CHECK(c, os_handle_open(server.fd));
        int owner = 0;
        {
            PlatformWatch pw(e);
            pw.add(l);
            pw.add(server);
            const u32 listening = l.families == (kNetV4 | kNetV6) ? 2u : 1u; // the listener's handle for each family
            KV_CHECK(c, pw.count == listening + 1 && pw.due == 0.0); // both watched, and no time asked for
            platform_watch(e, &owner, pw);
        }
        KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time); // nothing sent
        client.write_str("x");
        client.flush();
        t0 = time_now();
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake && time_now() - t0 < 2.0);
        // Not read: watched again at the next wait, which it ends too.
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        // Read: the next wait lasts its time.
        char buf[8];
        KV_CHECK(c, server.read(buf, sizeof buf) == 1);
        KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
        // Arrived before the wait began: the wait ends at once, and is not the pass that
        // reads it, so the socket is not watched again there. Read after, the next wait
        // lasts its time (it once fired again on what was read, and ended it).
        client.write_str("z");
        client.flush();
        for (u32 i = 0; i < 400 && !wake_seen(e) && !wake_watch_readable(server.fd); ++i) time_sleep(0.005); // the watch thread's wake, or the dispatcher's socket ready
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        time_sleep(0.05); // a second firing, were the socket watched again, lands here
        KV_CHECK(c, server.read(buf, sizeof buf) == 1);
        KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
        // Forgotten: what arrives wakes nothing.
        platform_unwatch(e, &owner);
        client.write_str("y");
        client.flush();
        KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
        // Read here, not left for a later read to take with what follows: loopback on macOS
        // can deliver the next byte after the wait it ends, and one left over spoils the
        // standing watch's counts below.
        KV_CHECK(c, server.read(buf, sizeof buf) == 1);
        // A handle knows what it names, and a watch takes each kind as this OS can. A
        // real file (a lock's) and a real child's pipes: every handle here is one the
        // platform issued, as any holder's is.
        char lock_path[400];
        LocalPath lock_dir;
        KV_CHECK(c, io_make_temp_dir("kv-wait-kinds", lock_dir));
        format(lock_path, sizeof lock_path, "%s/a.lock", lock_dir.c_str());
        Handle none, file;
        KV_CHECK(c, io_lock_file(lock_path, "wait_test", &file));
        KV_CHECK(c, !os_handle_open(none) && os_handle_kind(none) == OsKind::None);
        KV_CHECK(c, os_handle_open(file) && os_handle_kind(file) == OsKind::File && file != server.fd);
        KV_CHECK(c, os_handle_kind(server.fd) == OsKind::Socket && os_handle_kind(l.fds[0]) == OsKind::Socket && os_handle_kind(l.fds[1]) == ((l.families & kNetV6) ? OsKind::Socket : OsKind::None));
        // No child where the OS starts none (iOS, process_supported): its parts are left out.
        const bool kids = process_supported();
        Process child;
#if defined(_WIN32)
        KV_CHECK(c, child.shell("ping -n 3 127.0.0.1 >nul"));
#else
        if (kids) KV_CHECK(c, child.shell("sleep 2"));
#endif
        if (kids) KV_CHECK(c, os_handle_kind(child.out_fd) == OsKind::Pipe && os_handle_kind(child.err_fd) == OsKind::Pipe);
        {
            PlatformWatch pw(e);
            pw.add(none);                                  // nothing: nothing asked
            KV_CHECK(c, pw.count == 0 && pw.due == 0.0);
            pw.add(file);                                  // a mistake on any OS: one error line, not watched
            KV_CHECK(c, pw.count == 0 && pw.due == 0.0);
            f64 before = time_now();
            pw.add(child);                                 // its pipes watched (POSIX) or asked again soon (Windows), and its exit watched
#if defined(_WIN32)
            KV_CHECK(c, pw.count == 1 && pw.due > 0.0);    // the exit; the pipes soon
#else
            KV_CHECK(c, !kids ? pw.count == 0 : pw.due == 0.0 && (pw.count == 3 || (pw.count == 2 && !os_handle_open(child.process)))); // no exit handle: a kernel before 5.3
#endif
            KV_CHECK(c, pw.due == 0.0 || (pw.due >= before && pw.due <= time_now() + kPlatformSoon));
            pw.at(100.0);
            pw.at(50.0);
            pw.at(75.0);
            KV_CHECK(c, pw.due > 0.0 && pw.due <= 50.0);    // the earliest stands
        }
        // The socket beside what could not be watched is watched still.
        {
            PlatformWatch pw(e);
            pw.add(file);
            pw.add(server);
            KV_CHECK(c, pw.count == 1);
            platform_watch(e, &owner, pw);
        }
        client.write_str("z");
        client.flush();
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        KV_CHECK(c, server.read(buf, sizeof buf) > 0);
        // What is written and not yet sent: watched for room to write where the OS can say
        // (Linux, Android), else asked about soon, since nothing readable would say.
        const bool writes = platform_watches_write(e);
        server.write_str("queued");
        {
            PlatformWatch pw(e);
            pw.add(server);
            if (writes) KV_CHECK(c, pw.count == 1 && pw.want[0] == (kPlatformRead | kPlatformWrite) && pw.due == 0.0);
            else KV_CHECK(c, pw.count == 1 && pw.due > 0.0);
        }
        server.flush();
        // The peer's end read: nothing more will arrive, and the end itself stays readable
        // for good, so the socket is not watched; what it still has to say is asked about soon.
        {
            NetSocket asker, answerer;
            KV_CHECK(c, net_connect_local(l.port, &asker));
            for (u32 i = 0; i < 200 && !os_handle_open(answerer.fd); ++i) {
                Handle fd = l.accept();
                if (os_handle_open(fd)) answerer.adopt(fd); else time_sleep(0.005);
            }
            KV_CHECK(c, asker.shut_write(2.0) && answerer.read(buf, sizeof buf, 2.0) == -1 && answerer.ended && answerer.is_open());
            PlatformWatch pw(e);
            pw.add(answerer);
            KV_CHECK(c, pw.count == 0 && pw.due == 0.0);
            platform_watch(e, &owner, pw);
            KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
            answerer.write_str("answer");
            PlatformWatch again(e);
            again.add(answerer);
            if (writes) KV_CHECK(c, again.count == 1 && again.want[0] == kPlatformWrite && again.due == 0.0);
            else KV_CHECK(c, again.count == 0 && again.due > 0.0);
            asker.close();
            answerer.close();
        }
        platform_unwatch(e, &owner);

        // A closed handle is stale, everywhere at once: every copy stops naming anything,
        // and a watch that still lists it leaves it out instead of polling a dead number.
        Handle pipe_copy = child.out_fd, file_copy = file;
        child.close();
        io_unlock_file(file);
        KV_CHECK(c, !os_handle_open(pipe_copy) && os_handle_kind(pipe_copy) == OsKind::None);
        KV_CHECK(c, !os_handle_open(file_copy) && !os_handle_open(file));
        {
            NetListener gone;
            KV_CHECK(c, gone.open(0));
            Handle was = gone.fds[0];
            PlatformWatch pw(e);
            pw.add(gone);
            KV_CHECK(c, pw.count == (gone.families == (kNetV4 | kNetV6) ? 2u : 1u)); // a handle for each family it has
            platform_watch(e, &owner, pw);      // watched...
            gone.close();                       // ...and closed under the watch
            KV_CHECK(c, !os_handle_open(was));
            KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time); // no wake, no error: it is simply not there
            PlatformWatch again(e);
            again.add(was);                     // a stale handle is nothing to watch
            KV_CHECK(c, again.count == 0 && again.due == 0.0);
            platform_unwatch(e, &owner);
        }
        io_remove_tree(lock_dir.c_str());

        // A queue's task wakes the loop as it finishes: no poll for it.
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && q.start_tasks(1));
        {
            PlatformWatch pw(e);
            pw.add(q);
            KV_CHECK(c, pw.count == 0 && pw.due == 0.0); // nothing queued for the pump: no time asked
            platform_watch(e, &owner, pw);
        }
        IoTaskRequest tr;
        tr.fn = [](void*, const IoTaskCtl&) -> i32 { time_sleep(0.02); return 0; };
        Handle task = q.run_task(tr);
        t0 = time_now();
        KV_CHECK(c, !task.is_null() && platform_wait(e, 5.0) == PlatformWoken::Wake && time_now() - t0 < 2.0);
        q.pump();
        IoCompletion done;
        KV_CHECK(c, q.take(task, &done) && done.status == IoStatus::Done);
        q.free();
        platform_unwatch(e, &owner);

        // A child's exit ends the wait by itself, its pipes not watched at all, and is heard
        // once: the next wait, the same watch still stated, lasts its time.
        Process quiet;
#if defined(_WIN32)
        KV_CHECK(c, quiet.shell("ping -n 2 127.0.0.1 >nul")); // about a second
#else
        if (kids) KV_CHECK(c, quiet.shell("sleep 0.3"));
#endif
        if (os_handle_open(quiet.process) && os_handle_kind(quiet.process) == OsKind::Process) {
            {
                PlatformWatch pw(e);
                pw.add(quiet.process);
                KV_CHECK(c, pw.count == 1 && pw.due == 0.0);
                platform_watch(e, &owner, pw);
            }
            t0 = time_now();
            PlatformWoken ended = platform_wait(e, 10.0);
            f64 heard = time_now() - t0;
            KV_CHECK(c, ended == PlatformWoken::Wake && heard >= 0.2 && heard < 5.0);
            for (u32 i = 0; i < 1000 && quiet.running(); ++i) time_sleep(0.001); // the exit is seen as it is heard
            KV_CHECK(c, !quiet.running() && quiet.code == 0);
            KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
            KV_INFO("test", "a child's exit ended the wait %.3f s in", heard);
        } else {
            KV_INFO("test", "%s", kids ? "this OS gives no handle for a child's exit: not watched" : "this OS starts no child: not watched");
        }
        platform_unwatch(e, &owner);
        quiet.close();

        // A standing watch: added once, no waker, nothing stated again. What arrives ends
        // the wait; read, the next wait lasts its time; a stated watch beside it leaves it
        // standing; a socket with output queued asks to be looked at soon; closed, it is let
        // go, and its owner's set is the smaller for it.
        {
            int stands = 0;
            platform_watch_add(e, &stands, server);
            platform_watch_add(e, &stands, server); // twice is once
            client.write_str("s");
            client.flush();
            KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
            KV_CHECK(c, server.read(buf, sizeof buf) == 1);
            KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
            {
                PlatformWatch pw(e);
                pw.at(time_now() + 60.0);
                platform_watch(e, &stands, pw); // a stated set of nothing: the standing one stays
            }
            client.write_str("t");
            client.flush();
            KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
            KV_CHECK(c, server.read(buf, sizeof buf) == 1);
            KV_CHECK(c, platform_idle_time(e, 1.0) > kPlatformSoon);
            server.write_str("queued");     // the kernel takes it at the flush; until then, room for it (or soon)
            if (writes) {
                KV_CHECK(c, platform_idle_time(e, 1.0) > kPlatformSoon);
                PlatformState* ps = engine_module_state_as<PlatformState>(e, "platform");
                if (ps->dispatch) KV_CHECK(c, dispatch_want(ps->dispatch, server.fd) == (kPlatformRead | kPlatformWrite));
                KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake); // room at once: the kernel's buffer is empty
                server.flush();
                KV_CHECK(c, server.pending() == 0 && platform_idle_time(e, 1.0) > kPlatformSoon);
                if (ps->dispatch) KV_CHECK(c, dispatch_want(ps->dispatch, server.fd) == kPlatformRead);
                KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
            } else {
                KV_CHECK(c, platform_idle_time(e, 1.0) <= kPlatformSoon);
                server.flush();
                KV_CHECK(c, server.pending() == 0 && platform_idle_time(e, 1.0) > kPlatformSoon);
            }
            platform_watch_remove(e, &stands, server); // taken back: what arrives wakes nothing
            client.write_str("u");
            client.flush();
            KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
            KV_CHECK(c, server.read(buf, sizeof buf) == 1);
            NetListener lone;
            KV_CHECK(c, lone.open(0));
            platform_watch_add(e, &stands, lone);
            lone.close();                   // closed while standing: let go, no wake, no error
            KV_CHECK(c, platform_idle_time(e, 0.2) > kPlatformSoon);
            KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
            platform_unwatch(e, &stands);
        }
        server.close();
        client.close();
        l.close();
    }
    engine_shutdown(e);
}

// The record's suspicion (docs/design/thread-event-refactor.md, Shutdown and safety): a
// watched descriptor closed while the watch thread is in its poll, its number given out
// again to something readable. Were the thread to poll that number for an entry that no
// longer names it, it would match nothing, disarm nothing, and poll again at once: a spin
// until the loop next waited. Counted here as the thread's passes over 50 ms with no wait
// called. POSIX: Windows' watch holds sockets alone, and a SOCKET is not handed out again so.
void test_watch_reused_number(kv::TestCtx& c) {
    using namespace kv;
    c.begin("platform watch, a number given out again");
#if defined(_WIN32)
    KV_INFO("test", "not here: Windows' watch takes sockets, whose values are not given out again so");
#else
    const ModuleDesc* const list[] = {&platform_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    PlatformState* s = engine_module_state_as<PlatformState>(e, "platform");
    // Under a window's waiter: the watch thread is what this tests. Where there is a
    // dispatcher it polls only the inner epoll, which the closed pipe leaves before its close
    // returns (test_dispatch's case): nothing makes it return at all.
    FakeWindow win;
    os_event_init(&win.ev);
    PlatformWaiter fake = win.waiter();
    platform_set_waiter(e, &fake);
    int p[2];
    KV_CHECK(c, pipe(p) == 0);
    const int number = p[0];
    Handle h = os_handle_make(OsKind::Pipe, p[0], "test pipe");
    int owner = 0;
    platform_watch_add(e, &owner, h); // a standing member: the thread polls it from the next wait
    KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
    KV_CHECK(c, s && s->watch);
    time_sleep(0.02); // asleep in its poll, on the pipe and its own
    u64 before = wake_watch_passes(s->watch);

    // Closed under the poll, and its number taken by a new pipe's read end, with a byte in it.
    // Where the thread polls the dispatcher's epoll, nothing holds the old pipe's file once
    // it is closed: a copy keeps its read end open, so the byte below has a reader.
#if KV_PLATFORM_DISPATCH
    int copy = dup(p[0]);
    KV_CHECK(c, copy >= 0);
#endif
    close((int)os_handle_release(h));
    int q[2] = {-1, -1}, spare[16][2];
    u32 spares = 0;
    while (spares < 16 && pipe(q) == 0 && q[0] != number) { spare[spares][0] = q[0]; spare[spares][1] = q[1]; ++spares; q[0] = q[1] = -1; }
    KV_CHECK(c, q[0] == number);
    if (q[1] >= 0) KV_CHECK(c, write(q[1], "x", 1) == 1);
    // A poll under way holds the file it was given, not the number: on Linux it does not see
    // the new pipe at all. A byte down the old pipe, whose write end is still open, makes it
    // return for a number no entry names now: the case where nothing is disarmed.
    KV_CHECK(c, write(p[1], "y", 1) == 1);
    time_sleep(0.05);
    u64 during = wake_watch_passes(s->watch) - before;
    KV_INFO("test", "the watch thread made %llu passes in 50 ms with its member's number readable under another pipe",
            (unsigned long long)during);
#if KV_PLATFORM_DISPATCH
    KV_CHECK(c, during == 0); // the epoll it polls lost the pipe before the close: nothing there stirred
#else
    KV_CHECK(c, during >= 1 && during <= 2); // it returned, built its set without the closed member, and slept
#endif

    // The loop waits again: the closed member is let go, and nothing polls the number after.
    KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
    time_sleep(0.01);
    before = wake_watch_passes(s->watch);
    time_sleep(0.05);
    KV_CHECK(c, wake_watch_passes(s->watch) - before <= 1);

    platform_unwatch(e, &owner);
    platform_set_waiter(e, nullptr);
    os_event_destroy(&win.ev);
#if KV_PLATFORM_DISPATCH
    close(copy);
#endif
    if (q[0] >= 0) close(q[0]);
    if (q[1] >= 0) close(q[1]);
    close(p[1]);
    for (u32 i = 0; i < spares; ++i) { close(spare[i][0]); close(spare[i][1]); }
    engine_shutdown(e);
#endif
}

#if !defined(_WIN32)
namespace {
struct PipeWriter { int fd; f64 after; f64 sent; };
void write_later(void* arg) {
    PipeWriter& w = *(PipeWriter*)arg;
    kv::time_sleep(w.after);
    w.sent = kv::time_now();
    ssize_t r = write(w.fd, "w", 1);
    (void)r;
}
} // namespace
#endif

#if !defined(_WIN32)
namespace {
// Reads `want` bytes from `sock`, starting after `after` seconds: a peer that stops reading
// until the sender's kernel buffer has filled, then reads it all.
struct SlowReader { kv::NetSocket* sock; kv::f64 after; kv::u64 want; kv::u64 got; };
void read_later(void* arg) {
    SlowReader& r = *(SlowReader*)arg;
    kv::time_sleep(r.after);
    static char buf[65536];
    kv::f64 until = kv::time_now() + 20.0;
    while (r.got < r.want && kv::time_now() < until) {
        kv::i32 n = r.sock->read(buf, sizeof buf, 0.5);
        if (n > 0) r.got += (kv::u64)n;
        else if (n < 0) break;
    }
}

// A socket whose peer does not read, its kernel buffer full: no wake while the peer stalls,
// not one each 4 ms; one when the peer reads and the kernel takes more. Stated and standing.
void full_buffer(kv::TestCtx& c, kv::Engine& e, const char* under) {
    using namespace kv;
    NetListener l;
    NetSocket client, server;
    KV_CHECK(c, l.open(0) && net_connect_local(l.port, &client));
    for (u32 i = 0; i < 200 && !os_handle_open(server.fd); ++i) {
        Handle fd = l.accept();
        if (os_handle_open(fd)) server.adopt(fd); else time_sleep(0.005);
    }
    KV_CHECK(c, os_handle_open(server.fd));
    server.out_limit = 64u << 20;
    static u8 chunk[65536];
    u64 sent = 0;
    // Full, and settled: the kernel grows a socket's buffers for a while after the first
    // refusal (autotuning), and room it makes is room to write. Topped up until 20 ms go by
    // in which it takes nothing.
    auto fill = [&]() {
        for (u32 round = 0; round < 100; ++round) {
            for (u32 i = 0; i < 1000 && server.pending() == 0; ++i) {
                KV_CHECK(c, server.write(chunk, sizeof chunk));
                sent += sizeof chunk;
                server.flush();
            }
            time_sleep(0.02);
            u32 was = server.pending();
            server.flush();
            if (server.pending() == was && was > 0) return;
        }
        KV_CHECK(c, !"the kernel's buffer never settled");
    };
    fill();
    u64 consumed = 0; // what the client has read so far
    for (int standing = 0; standing < 2; ++standing) {
        int owner = 0;
        if (standing) platform_watch_add(e, &owner, server);
        else {
            PlatformWatch pw(e);
            pw.add(server);
            KV_CHECK(c, pw.count == 1 && pw.want[0] == (kPlatformRead | kPlatformWrite) && pw.due == 0.0);
            platform_watch(e, &owner, pw);
        }
        KV_CHECK(c, platform_idle_time(e, 1.0) > kPlatformSoon);
        // The peer stalls for 0.3 s. Polled every 4 ms that would be 75 looks; heard, it is
        // none, or a few where the kernel made room by itself (the peer's side compacts its
        // queue and opens its window): each of those a wake the flush after it used.
        u32 wakes = 0, idle_wakes = 0;
        // Each wait after platform_idle_time, as a loop's is: that is where a standing socket's
        // interest follows its queue. A stated owner states again after each flush, as its
        // waker would each pass: a watch stated while the queue was full asks for room for
        // good, and once the queue empties every wait would end.
        auto restate = [&]() {
            if (standing) return;
            PlatformWatch again(e);
            again.add(server);
            platform_watch(e, &owner, again);
        };
        for (f64 until = time_now() + 0.3; time_now() < until;) {
            if (platform_wait(e, platform_idle_time(e, until - time_now())) != PlatformWoken::Wake) continue;
            ++wakes;
            u32 was = server.pending();
            server.flush();
            if (server.pending() == was) ++idle_wakes;
            restate();
        }
        KV_INFO("test", "write interest %s, %s: %u wakes in a 0.3 s stall, %u of them for nothing, %u bytes still queued", under,
                standing ? "standing" : "stated", wakes, idle_wakes, server.pending());
        KV_CHECK(c, wakes <= 3 && idle_wakes == 0);
        // The kernel may have taken what was left: queued again, so the reader frees room.
        for (u32 i = 0; i < 1000 && server.pending() == 0; ++i) {
            KV_CHECK(c, server.write(chunk, sizeof chunk));
            sent += sizeof chunk;
            server.flush();
        }
        restate();
        // The peer reads all of it, from 50 ms on: the kernel takes more, and the wait ends.
        SlowReader rd{&client, 0.05, 0, 0};
        rd.want = sent - consumed; // everything written so far
        OsThread th;
        KV_CHECK(c, os_thread_start(&th, read_later, &rd, "test"));
        KV_CHECK(c, platform_wait(e, platform_idle_time(e, 5.0)) == PlatformWoken::Wake);
        // The rest, a wake at a time.
        for (u32 i = 0; i < 5000 && server.pending(); ++i) {
            server.flush();
            restate();
            if (server.pending()) platform_wait(e, platform_idle_time(e, 1.0));
        }
        KV_CHECK(c, server.pending() == 0);
        os_thread_join(&th);
        consumed += rd.got;
        KV_CHECK(c, consumed == sent);
        platform_unwatch(e, &owner);
        if (standing) break;
        fill(); // full again, for the standing round
    }
    KV_INFO("test", "write interest %s: %llu KB through a stalled peer", under, (unsigned long long)(sent >> 10));
    server.close();
    client.close();
    l.close();
}
} // namespace
#endif

// Write interest (Events slice 2, EV15): a socket with output queued is woken when the
// kernel takes more, under the dispatcher and under a window's watch thread.
void test_write_interest(kv::TestCtx& c) {
    using namespace kv;
    c.begin("platform write interest");
#if defined(_WIN32) || defined(__APPLE__)
    KV_INFO("test", "not here: this OS asks again soon for a socket with output queued (slice 8)");
#else
    const ModuleDesc* const list[] = {&platform_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KV_CHECK(c, platform_watches_write(e));
    full_buffer(c, e, "with no window");
    FakeWindow win;
    os_event_init(&win.ev);
    PlatformWaiter fake = win.waiter();
    platform_set_waiter(e, &fake);
    full_buffer(c, e, "under a window's watch thread");
    platform_set_waiter(e, nullptr);
    os_event_destroy(&win.ev);
    engine_shutdown(e);
#endif
}

// The dispatcher (Events slice 2, EV12 to EV14, EV17): with no window, every handle in one
// epoll on the loop's own thread, no watch thread, and platform_wake by an eventfd.
void test_dispatch(kv::TestCtx& c) {
    using namespace kv;
    c.begin("platform dispatcher");
#if !KV_PLATFORM_DISPATCH
    KV_INFO("test", "not here: this OS has no dispatcher yet (slice 8)");
#else
    const ModuleDesc* const list[] = {&platform_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    PlatformState* s = engine_module_state_as<PlatformState>(e, "platform");
    KV_CHECK(c, s && s->dispatch);
    if (!s || !s->dispatch) { engine_shutdown(e); return; }
    char buf[64];

    // Two wakes before the wait: one return, and the next wait lasts its time (the second
    // wake found the flag set and wrote nothing; the first's write, taken by the flag, ends
    // one epoll early and the loop waits out the rest).
    platform_wake(e);
    platform_wake(e);
    KV_CHECK(c, platform_wait(e, 1.0) == PlatformWoken::Wake);
    f64 t0 = time_now();
    KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
    KV_CHECK(c, time_now() - t0 >= 0.049);

    // A pipe written while the wait is under way ends it, and no watch thread is started.
    int p[2];
    KV_CHECK(c, pipe(p) == 0);
    Handle h = os_handle_make(OsKind::Pipe, p[0], "test pipe");
    int owner = 0;
    platform_watch_add(e, &owner, h);
    KV_CHECK(c, dispatch_held(s->dispatch) == 1 && !s->watch);
    PipeWriter pw{p[1], 0.05, 0.0};
    OsThread th;
    KV_CHECK(c, os_thread_start(&th, write_later, &pw, "test"));
    t0 = time_now();
    PlatformWoken why = platform_wait(e, 5.0);
    f64 woke = time_now();
    os_thread_join(&th);
    KV_CHECK(c, why == PlatformWoken::Wake && woke >= pw.sent && woke - t0 < 2.0);
    KV_INFO("test", "a pipe written mid-wait ended it %.3f ms after the write", (woke - pw.sent) * 1e3);
    KV_CHECK(c, dispatch_stirred(s->dispatch).len == 1 && dispatch_stirred(s->dispatch)[0] == h);
    // Unread, the next wait is ended too (level-triggered); read, it lasts its time.
    KV_CHECK(c, platform_wait(e, 1.0) == PlatformWoken::Wake);
    // Which handle stirred (EV18), asked in the pass after the wait: the pipe did; a second
    // pipe held beside it did not; one the loop never waited on cannot be told (true, and a
    // dev build's warning); a pass that did not follow a wait cannot either.
    {
        int p2[2];
        KV_CHECK(c, pipe(p2) == 0);
        Handle quiet = os_handle_make(OsKind::Pipe, p2[0], "test pipe, quiet");
        int p3[2];
        KV_CHECK(c, pipe(p3) == 0);
        Handle unwatched = os_handle_make(OsKind::Pipe, p3[0], "test pipe, not watched");
        platform_watch_add(e, &owner, quiet);
        KV_CHECK(c, platform_wait(e, 1.0) == PlatformWoken::Wake);
        platform_pump(e);
        KV_CHECK(c, platform_stirred(e, h) && !platform_stirred(e, quiet));
        KV_CHECK(c, platform_stirred(e, unwatched));
        KV_CHECK(c, !platform_stirred(e, Handle{}));
        platform_pump(e); // a second pass with no wait between: the dispatcher is asked again, with no time
        KV_CHECK(c, platform_stirred(e, h) && !platform_stirred(e, quiet));
        KV_CHECK(c, read(p[0], buf, sizeof buf) == 1);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time); // timed out: nothing stirred
        platform_pump(e);
        KV_CHECK(c, !platform_stirred(e, h) && !platform_stirred(e, quiet));
        platform_wake(e);                                            // a wake from elsewhere: no handle stirred
        KV_CHECK(c, platform_wait(e, 1.0) == PlatformWoken::Wake);
        platform_pump(e);
        KV_CHECK(c, !platform_stirred(e, h));
        platform_watch_remove(e, &owner, quiet);
        close((int)os_handle_release(quiet));
        close((int)os_handle_release(unwatched));
        close(p2[1]);
        close(p3[1]);
    }
    KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);

    // The waiter set and cleared with an owner registered (EV20): the dispatcher holds it
    // throughout; under the window the watch thread polls the inner epoll's one descriptor,
    // and goes when the window does.
    {
        FakeWindow win;
        os_event_init(&win.ev);
        PlatformWaiter fake = win.waiter();
        platform_set_waiter(e, &fake);
        KV_CHECK(c, dispatch_held(s->dispatch) == 1 && s->watch);
        KV_CHECK(c, write(p[1], "a", 1) == 1);
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake); // the watch thread's platform_wake
        platform_pump(e);
        KV_CHECK(c, platform_stirred(e, h));                       // told exactly under the window too: a look into the inner
        KV_CHECK(c, read(p[0], buf, sizeof buf) == 1);
        platform_pump(e);
        KV_CHECK(c, !platform_stirred(e, h));
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        platform_wake(e);                                          // the window's wake, as before
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        // The eventfd is not in what the thread polls: a wake taken by the window's wait
        // leaves it written, and the thread sleeps through that, not spinning on it.
        time_sleep(0.01);
        u64 before = wake_watch_passes(s->watch);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        time_sleep(0.02);
        KV_CHECK(c, wake_watch_passes(s->watch) - before <= 1);
        // More than the thread's 64: under the window, as without it.
        {
            constexpr u32 kN = 100;
            int ends[kN][2];
            Handle hs[kN];
            u32 made = 0;
            int many = 0;
            for (; made < kN && pipe(ends[made]) == 0; ++made) hs[made] = os_handle_make(OsKind::Pipe, ends[made][0], "test pipe");
            KV_CHECK(c, made == kN);
            for (u32 i = 0; i < made; ++i) platform_watch_add(e, &many, hs[i]);
            KV_CHECK(c, dispatch_held(s->dispatch) == made + 1);
            KV_CHECK(c, platform_idle_time(e, 1.0) > kPlatformSoon);
            KV_CHECK(c, write(ends[91][1], "m", 1) == 1);
            KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
            platform_pump(e);
            KV_CHECK(c, platform_stirred(e, hs[91]) && !platform_stirred(e, hs[90]) && !platform_stirred(e, h));
            KV_CHECK(c, read(ends[91][0], buf, sizeof buf) == 1);
            KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
            platform_unwatch(e, &many);
            for (u32 i = 0; i < made; ++i) { close((int)os_handle_release(hs[i])); close(ends[i][1]); }
            KV_CHECK(c, dispatch_held(s->dispatch) == 1);
        }
        // A window's wait that answers -1 (closed): the dispatcher's outer epoll, which hears
        // the eventfd and, through the inner, the handles.
        {
            PlatformWaiter closed = fake;
            closed.wait = [](void*, f64) { return -1; };
            platform_set_waiter(e, &closed);
            KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
            platform_wake(e);
            KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
            KV_CHECK(c, write(p[1], "w", 1) == 1);
            KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake && dispatch_stirred(s->dispatch).len == 1 && dispatch_stirred(s->dispatch)[0] == h);
            platform_pump(e);
            KV_CHECK(c, platform_stirred(e, h));
            KV_CHECK(c, read(p[0], buf, sizeof buf) == 1);
            // The watch thread is still polling the inner epoll, and its platform_wake for
            // the same byte may come after the outer wait took it: one wake more, at most.
            PlatformWoken after = platform_wait(e, 0.05);
            if (after == PlatformWoken::Wake) after = platform_wait(e, 0.05);
            KV_CHECK(c, after == PlatformWoken::Time);
            platform_set_waiter(e, &fake);
        }
        platform_set_waiter(e, nullptr);
        KV_CHECK(c, dispatch_held(s->dispatch) == 1 && !s->watch);
        KV_CHECK(c, write(p[1], "b", 1) == 1);
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        KV_CHECK(c, read(p[0], buf, sizeof buf) == 1);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        os_event_destroy(&win.ev);
    }

    // Closed while held, with a copy of its descriptor still open (as a child's would be):
    // the epoll would keep it, so it is taken out before the close returns. Its number
    // given out again is held afresh.
    {
        int copy = dup(p[0]);
        KV_CHECK(c, copy >= 0);
        const int number = p[0];
        close((int)os_handle_release(h));
        KV_CHECK(c, dispatch_held(s->dispatch) == 0);
        KV_CHECK(c, write(p[1], "c", 1) == 1); // readable through the copy: were it held, it would wake
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        int q[2];
        KV_CHECK(c, pipe(q) == 0 && q[0] == number);
        Handle h2 = os_handle_make(OsKind::Pipe, q[0], "test pipe again");
        platform_watch_add(e, &owner, h2); // its owner's set, the closed one left out
        KV_CHECK(c, dispatch_held(s->dispatch) == 1);
        KV_CHECK(c, write(q[1], "d", 1) == 1);
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake && dispatch_stirred(s->dispatch).len == 1 && dispatch_stirred(s->dispatch)[0] == h2);
        platform_unwatch(e, &owner);
        KV_CHECK(c, dispatch_held(s->dispatch) == 0);
        close((int)os_handle_release(h2));
        close(q[1]);
        close(copy);
        close(p[1]);
    }

    // 200 handles: no limit of 64. Two owners give one of them both: held once, let go with
    // the last.
    {
        constexpr u32 kN = 200;
        int ends[kN][2];
        Handle hs[kN];
        u32 made = 0;
        for (; made < kN && pipe(ends[made]) == 0; ++made) hs[made] = os_handle_make(OsKind::Pipe, ends[made][0], "test pipe");
        KV_CHECK(c, made == kN);
        for (u32 i = 0; i < made; ++i) platform_watch_add(e, &owner, hs[i]);
        int other = 0;
        platform_watch_add(e, &other, hs[0]);
        KV_CHECK(c, dispatch_held(s->dispatch) == made);
        KV_CHECK(c, platform_idle_time(e, 1.0) > kPlatformSoon); // all held: nothing asks soon
        KV_CHECK(c, write(ends[173][1], "e", 1) == 1);
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake && dispatch_stirred(s->dispatch).len == 1 && dispatch_stirred(s->dispatch)[0] == hs[173]);
        KV_CHECK(c, read(ends[173][0], buf, sizeof buf) == 1);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        platform_unwatch(e, &owner);
        KV_CHECK(c, dispatch_held(s->dispatch) == 1);
        KV_CHECK(c, write(ends[0][1], "f", 1) == 1);
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        platform_unwatch(e, &other);
        KV_CHECK(c, dispatch_held(s->dispatch) == 0);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        for (u32 i = 0; i < made; ++i) { close((int)os_handle_release(hs[i])); close(ends[i][1]); }
    }

    // A read on the ring (io_uring): its descriptor is watched while the read is out, not
    // asked about soon, and the read's completion ends the wait.
    {
        IoQueue q;
        LocalPath dir;
        char path[400];
        KV_CHECK(c, io_make_temp_dir("kv-wait-ring", dir));
        format(path, sizeof path, "%s/a.bin", dir.c_str());
        static u8 bytes[1u << 20];
        KV_CHECK(c, io_write_file(path, bytes, sizeof bytes));
        if (q.init(mem_general(), 16, IoBackend::Ring) && os_handle_open(q.wake_handle())) {
            KV_CHECK(c, os_handle_kind(q.wake_handle()) == OsKind::Ring);
            IoRequest rq;
            rq.path = path;
            Handle r = q.read_file(rq);
            q.pump(); // handed to the ring
            KV_CHECK(c, !r.is_null() && (q.in_flight == 1 || q.completed_count() == 1));
            {
                PlatformWatch rw(e);
                rw.add(q);
                if (q.in_flight) KV_CHECK(c, rw.count == 1 && rw.handles[0] == q.wake_handle() && rw.due == 0.0);
                platform_watch(e, &owner, rw);
            }
            if (q.in_flight) KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
            q.pump();
            IoCompletion done;
            KV_CHECK(c, q.take(r, &done) && done.status == IoStatus::Done && done.bytes.size == sizeof bytes);
            done.bytes.free();
            platform_unwatch(e, &owner);
            KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time); // taken: the ring is quiet
            // The platform's own queue: its ring is in the wait while a read is out, and the idle
            // time asks nothing of it.
            IoQueue* pq = platform_io(e);
            if (os_handle_open(pq->wake_handle())) {
                Handle r2 = pq->read_file(rq);
                platform_pump(e);
                if (pq->in_flight) {
                    KV_CHECK(c, platform_idle_time(e, 1.0) > kPlatformSoon);
                    KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
                }
                platform_pump(e);
                KV_CHECK(c, pq->take(r2, &done) && done.status == IoStatus::Done);
                done.bytes.free();
                KV_CHECK(c, platform_idle_time(e, 0.5) > kPlatformSoon);
            }
        } else {
            KV_INFO("test", "no ring with a descriptor here (io_uring): the ring's wait is not tested");
        }
        q.free();
        io_remove_tree(dir.c_str());
    }

    // Time to the microsecond: a wait under a millisecond is kept (the least of ten, so a
    // busy machine's late wakes do not count). Then the fallback for a kernel before 5.11,
    // forced: rounded up to a whole millisecond, never cut short.
    {
        f64 least = 1.0;
        for (u32 i = 0; i < 10; ++i) {
            t0 = time_now();
            KV_CHECK(c, platform_wait(e, 0.0003) == PlatformWoken::Time);
            f64 took = time_now() - t0;
            KV_CHECK(c, took >= 0.0003);
            if (took < least) least = took;
        }
        KV_INFO("test", "a wait of 0.3 ms took %.3f ms at the least", least * 1e3);
        KV_CHECK(c, least < 0.0009);
        dispatch_force_ms(true);
        least = 1.0;
        u32 whole = 0;
        for (u32 i = 0; i < 5; ++i) {
            t0 = time_now();
            KV_CHECK(c, platform_wait(e, 0.0003) == PlatformWoken::Time);
            f64 took = time_now() - t0;
            KV_CHECK(c, took >= 0.0003); // never cut short
            if (took >= 0.00095) ++whole;
            if (took < least) least = took;
        }
        KV_INFO("test", "forced to milliseconds, a wait of 0.3 ms took %.3f ms at the least", least * 1e3);
        // Rounded up: a whole millisecond, where epoll_pwait2 keeps 0.3. Not every one: an
        // epoll_wait interrupted (EINTR) leaves the loop less than a millisecond to wait out,
        // and it waits that, rounded up again from there (seen: 0.43 ms, 0.9 ms). Most are.
        KV_CHECK(c, whole >= 3);
        Waker w{&e, 0.02, 0.0};
        KV_CHECK(c, os_thread_start(&th, wake_later, &w, "test"));
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        os_thread_join(&th);
        dispatch_force_ms(false);
    }

    engine_shutdown(e);
#endif
}
