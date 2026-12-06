// Korvid platform: PlatformWatch, the one way an owner says what a waiting loop is woken by
// (module.h). Each kind of thing is turned here into what this OS can do about it: a
// handle for the watching thread (wake_watch.h), a call the thing makes itself, or a time
// to be asked again.
#include "korvid/platform/module.h"
#include "korvid/platform/fs_watch.h"
#include "korvid/platform/net.h"
#include "korvid/platform/process.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/time.h"
#include "wake_watch.h"

namespace kv {

namespace {
// What a watcher or a queue calls, on a thread of the OS's or a worker's: the loop's wait ends.
void wake_engine(void* engine) { platform_wake(*(Engine*)engine); }
} // namespace

void PlatformWatch::at(f64 when) {
    if (when > 0.0 && (due <= 0.0 || when < due)) due = when;
}

void PlatformWatch::soon() { at(time_now() + kPlatformSoon); }

namespace {
// `h` for `w`, its interest joined to what it has if it is there already. False if it could
// not be watched (soon has been asked instead).
bool add_want(PlatformWatch& pw, Handle h, u8 w) {
    for (u32 i = 0; i < pw.count; ++i)
        if (pw.handles[i] == h) { pw.want[i] |= w; return true; }
    if (!platform_watches_kind(*pw.engine, os_handle_kind(h)) || pw.count == KV_COUNTOF(pw.handles)) { pw.soon(); return false; }
    pw.handles[pw.count] = h;
    pw.want[pw.count++] = w;
    return true;
}
} // namespace

void PlatformWatch::add(Handle h) {
    if (!os_handle_open(h)) return;
    if (os_handle_kind(h) == OsKind::File) {
        KV_ERROR("platform", "PlatformWatch: a file's handle wakes nothing (a file on a disk can always be read); it is not watched");
        return;
    }
    add_want(*this, h, kPlatformRead);
}

void PlatformWatch::add(const NetListener& l) { add(l.fds[0]); add(l.fds[1]); } // a socket for each family

void PlatformWatch::add(const NetDatagram& d) { add(d.fds[0]); add(d.fds[1]); } // nothing queues: nothing to ask about soon

void PlatformWatch::add(const NetSocket& s) {
    if (!s.is_open()) return;
    if (!s.ended) add(s.fd); // after the peer's end nothing more arrives, and the end itself would wake every wait
    if (!s.out.len) return;
    // Queued: woken when the kernel takes more, where the OS can say; else flushed again shortly.
    if (!platform_watches_write(*engine) || !add_want(*this, s.fd, kPlatformWrite)) soon();
}

void PlatformWatch::add(FsWatcher& w) {
    if (!w.is_open()) return;
    Handle h = w.wake_handle();
    if (os_handle_open(h)) add(h);
    else w.set_wake(wake_engine, engine); // where the OS calls instead; false where it cannot, and due() then says soon
    at(w.due());
}

void PlatformWatch::add(const Process& p) {
    if (!p.is_open()) return;
    add(p.out_fd);
    add(p.err_fd);
    if (p.exited) return; // running() has seen the end: nothing more will come
    // The exit, where the OS gives it as a handle (Windows' process handle, a pidfd, a
    // kqueue): a child that closed its pipes early, or never wrote, still wakes the loop.
    if (os_handle_open(p.process) && platform_watches_kind(*engine, OsKind::Process)) add(p.process);
    else if (!os_handle_open(p.out_fd) && !os_handle_open(p.err_fd)) soon(); // only running() can tell
}

void PlatformWatch::add(IoQueue& q) {
    q.set_wake(wake_engine, engine);
    // The workers call when a task finishes. A read in flight on a ring with a descriptor
    // (io_uring) is heard by it: ready while a completion waits for the pump. A read queued
    // (the ring was full when the pump handed reads over), or in flight on a ring with none,
    // says nothing till the pump runs: soon.
    if (q.queued.len) soon();
    else if (q.in_flight) {
        Handle h = q.wake_handle();
        if (os_handle_open(h)) add(h);
        else soon();
    }
}

namespace {

PlatformState* members_of(Engine& e) { return engine_module_state_as<PlatformState>(e, "platform"); }

// Gives the dispatcher (or the thread) what `owner` is watched for now: what it stated and
// what stands, each handle once with the interests joined. A standing socket asks for room
// to write while its kOsQueued flag is up (where the OS can say), and remembers what it saw
// for platform_members_interest. A standing handle of a kind this OS cannot watch (a pipe
// on Windows) is not held: platform_members_interest asks about it instead. False as
// platform_wake_set.
bool members_push(Engine& e, PlatformState& s, const void* owner) {
    Array<Handle>& list = s.push_list;
    Array<u8>& wants = s.push_wants;
    list.clear();
    wants.clear();
    bool writes = platform_watches_write(e);
    for (PlatformState::WatchMember& m : s.members) {
        if (m.owner != owner || !os_handle_open(m.h)) continue;
        if (m.standing && !platform_watches_kind(e, os_handle_kind(m.h))) continue;
        u8 w = m.want;
        if (m.standing && os_handle_kind(m.h) == OsKind::Socket) {
            m.queued = os_handle_flag(m.h, kOsQueued);
            if (m.queued && writes) w |= kPlatformWrite;
        }
        u32 at = list.len;
        for (u32 i = 0; i < list.len; ++i) if (list.data[i] == m.h) { at = i; break; }
        if (at == list.len) { list.push(m.h); wants.push(w); }
        else wants.data[at] |= w;
    }
    return platform_wake_set(e, owner, list.data, wants.data, list.len);
}

// Takes out `owner`'s members that `drop` says go; true if any did.
template <class F>
bool members_drop(PlatformState& s, const void* owner, F drop) {
    bool any = false;
    for (u32 i = 0; i < s.members.len;) {
        if (s.members.data[i].owner == owner && drop(s.members.data[i])) {
            s.members.data[i] = s.members.data[--s.members.len];
            any = true;
        } else {
            ++i;
        }
    }
    return any;
}

void member_add(Engine& e, const void* owner, Handle h) {
    PlatformState* s = members_of(e);
    if (!s || !os_handle_open(h)) return;
    for (const PlatformState::WatchMember& m : s->members) if (m.owner == owner && m.h == h && m.standing) return;
    s->members.push(PlatformState::WatchMember{owner, h, true, kPlatformRead, false});
    if (!members_push(e, *s, owner)) engine_want_wake_at(e, time_now() + kPlatformSoon);
}

void member_remove(Engine& e, const void* owner, Handle h) {
    PlatformState* s = members_of(e);
    if (!s) return;
    if (members_drop(*s, owner, [&](const PlatformState::WatchMember& m) { return m.standing && m.h == h; })) members_push(e, *s, owner);
}

} // namespace

void platform_watch(Engine& e, const void* owner, const PlatformWatch& w) {
    f64 due = w.due;
    PlatformState* s = members_of(e);
    bool taken = false;
    if (s) {
        // What it stated before goes; what stands stays.
        members_drop(*s, owner, [](const PlatformState::WatchMember& m) { return !m.standing; });
        for (u32 i = 0; i < w.count; ++i) s->members.push(PlatformState::WatchMember{owner, w.handles[i], false, w.want[i], false});
        taken = members_push(e, *s, owner);
    }
    // They could not all be held (under a window, 64 in every owner's sets together, or no
    // thread at all): asked again soon, as a loop that polls would.
    if (!taken) {
        f64 soon = time_now() + kPlatformSoon;
        if (due <= 0.0 || soon < due) due = soon;
    }
    if (due > 0.0) engine_want_wake_at(e, due);
}

void platform_unwatch(Engine& e, const void* owner) {
    if (PlatformState* s = members_of(e)) members_drop(*s, owner, [](const PlatformState::WatchMember&) { return true; });
    platform_wake_set(e, owner, nullptr, nullptr, 0);
}

void platform_watch_add(Engine& e, const void* owner, Handle h) { member_add(e, owner, h); }
void platform_watch_add(Engine& e, const void* owner, const NetListener& l) { member_add(e, owner, l.fds[0]); member_add(e, owner, l.fds[1]); }
void platform_watch_add(Engine& e, const void* owner, const NetSocket& sock) { member_add(e, owner, sock.fd); }
void platform_watch_add(Engine& e, const void* owner, const NetDatagram& d) { member_add(e, owner, d.fds[0]); member_add(e, owner, d.fds[1]); }
void platform_watch_add(Engine& e, const void* owner, const Process& p) {
    member_add(e, owner, p.out_fd);
    member_add(e, owner, p.err_fd);
    member_add(e, owner, p.process); // its exit, where the OS gives a handle for it
}

void platform_watch_remove(Engine& e, const void* owner, Handle h) { member_remove(e, owner, h); }
void platform_watch_remove(Engine& e, const void* owner, const NetListener& l) { member_remove(e, owner, l.fds[0]); member_remove(e, owner, l.fds[1]); }
void platform_watch_remove(Engine& e, const void* owner, const NetSocket& sock) { member_remove(e, owner, sock.fd); }
void platform_watch_remove(Engine& e, const void* owner, const NetDatagram& d) { member_remove(e, owner, d.fds[0]); member_remove(e, owner, d.fds[1]); }
void platform_watch_remove(Engine& e, const void* owner, const Process& p) {
    member_remove(e, owner, p.out_fd);
    member_remove(e, owner, p.err_fd);
    member_remove(e, owner, p.process);
}

void platform_members_move(Engine& e, PlatformState& s, bool from_watch) {
    for (u32 i = 0; i < s.members.len; ++i) {
        const void* owner = s.members.data[i].owner;
        bool seen = false;
        for (u32 j = 0; j < i && !seen; ++j) seen = s.members.data[j].owner == owner;
        if (seen) continue;
        if (from_watch) { if (s.watch) wake_watch_set(s.watch, owner, nullptr, nullptr, 0); }
        else dispatch_set(s.dispatch, owner, nullptr, nullptr, 0);
        if (!members_push(e, s, owner)) engine_want_wake_at(e, time_now() + kPlatformSoon);
    }
}

void platform_members_tend(Engine& e) {
    PlatformState* s = members_of(e);
    if (s && s->members.len) (void)platform_members_interest(e, *s); // the letting-go and the interests; the answer is an idle wait's
}

bool platform_members_interest(Engine& e, PlatformState& s) {
    bool soon = false;
    bool writes = platform_watches_write(e);
    const void* repush = nullptr; // an owner whose standing socket's queue filled or emptied since its last push
    for (u32 i = 0; i < s.members.len;) {
        const PlatformState::WatchMember m = s.members.data[i];
        if (!m.standing) { ++i; continue; }
        if (!os_handle_open(m.h)) {
            // Closed: it stands no more, and its owner's set goes to the thread again
            // without it, so its place there is free for another.
            s.members.data[i] = s.members.data[--s.members.len];
            members_push(e, s, m.owner);
            continue;
        }
        OsKind kind = os_handle_kind(m.h);
        if (!platform_watches_kind(e, kind)) soon = true; // a pipe on Windows
        else if (kind == OsKind::Socket) {
            bool queued = os_handle_flag(m.h, kOsQueued);
            if (queued && !writes) soon = true;                   // output still to send, and no way to hear room for it
            else if (writes && queued != m.queued) {              // room to write asked for, or no longer
                if (repush && repush != m.owner) members_push(e, s, repush);
                repush = m.owner;
            }
        }
        ++i;
    }
    if (repush) members_push(e, s, repush);
    return soon;
}

} // namespace kv
