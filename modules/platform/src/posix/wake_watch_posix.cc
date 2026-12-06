// Korvid platform: the sockets platform_wake_set is given, watched from one thread blocked
// in poll (KR26). A pipe wakes the thread when the set changes or it is to stop. A socket
// that can be read wakes the loop once and is left out of the poll until the loop's next
// wait arms it again (wake_watch_rearm), by which time the pass it woke has read it.
//
// On Apple the thread waits in kevent instead, on a kqueue made for each wait: Darwin's
// close() waits for every other thread's use of the descriptor to end, and a poll blocked on
// it is one, so closing a watched socket would wait for the poll, which nothing wakes. A
// kqueue's registration is no such use: close() drops it, and the wait goes on.
#include "../wake_watch.h"
#include "../platform_state.h"
#include "korvid/core/atomic.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <stdint.h>
#include <sys/event.h>
#endif

namespace kv {

namespace {

constexpr u32 kMaxWatched = 64;

} // namespace

struct WakeWatch {
    PlatformState* s = nullptr;
    OsMutex  lock;
    // `once`: a child's exit, which happens once and stays readable after: heard once, never rearmed.
    // `fired_at`: the platform's wait_returns when it last fired (wake_watch_rearm).
    // `want`: kPlatformRead, kPlatformWrite (POLLOUT; not on Apple's kevent path).
    struct Entry { const void* owner; Handle fd; bool armed; bool once; u8 want; u64 fired_at; };
    Entry    list[kMaxWatched];
    u32      count = 0;
    bool     fired = false; // something is left out of the poll that a rearm may put back
    bool     stop  = false;
    int      ctl[2] = {-1, -1}; // the thread's own pipe: a byte in it means look again
    OsThread thread;
    bool     running = false;
    u64      passes  = 0; // atomic: wake_watch_passes
};

namespace {

void poke(WakeWatch& w) {
    char b = 1;
    ssize_t r = write(w.ctl[1], &b, 1); // full: the thread has one waiting already
    (void)r;
}

void watch_main(void* arg) {
    WakeWatch& w = *(WakeWatch*)arg;
    struct pollfd fds[kMaxWatched + 1];
    for (;;) {
        u32 n = 0;
        fds[n++] = {w.ctl[0], POLLIN, 0};
        os_mutex_lock(&w.lock);
        if (w.stop) { os_mutex_unlock(&w.lock); return; }
        for (u32 i = 0; i < w.count; ++i)
            if (w.list[i].armed) {
                // What the handle names now: one closed since it was stated is stale, and left out,
                // where its number would have been polled for whatever has it next.
                i64 v = os_handle_value(w.list[i].fd);
                if (v < 0) continue;
                // Two owners giving one handle: one pollfd each, both disarmed when it fires.
                short ev = (short)(((w.list[i].want & kPlatformRead) ? POLLIN : 0) | ((w.list[i].want & kPlatformWrite) ? POLLOUT : 0));
                fds[n++] = {(int)v, ev, 0};
            }
        os_mutex_unlock(&w.lock);
#if defined(__APPLE__)
        int kq = kqueue();
        if (kq < 0) {
            KV_ERROR("platform", "the socket watch stops: no kqueue (%d)", errno);
            return;
        }
        for (u32 k = 0; k < n; ++k) {
            struct kevent ch;
            EV_SET(&ch, fds[k].fd, EVFILT_READ, EV_ADD, 0, 0, (void*)(uintptr_t)k);
            (void)kevent(kq, &ch, 1, nullptr, 0, nullptr); // refused: closed since it was stated, and left out
        }
        struct kevent got[kMaxWatched + 1];
        int r = kevent(kq, nullptr, 0, got, (int)n, nullptr);
        int why = errno;
        atomic_add_fetch(&w.passes, (u64)1, MO_RELAXED);
        close(kq);
        if (r < 0) {
            if (why == EINTR) continue;
            KV_ERROR("platform", "the socket watch stops: kevent failed (%d)", why);
            return;
        }
        for (int i = 0; i < r; ++i) {
            uintptr_t k = (uintptr_t)got[i].udata;
            if (!(got[i].flags & EV_ERROR) && k < n) fds[k].revents = POLLIN; // data, a connection, or the end
        }
#else
        int r = poll(fds, (nfds_t)n, -1);
        atomic_add_fetch(&w.passes, (u64)1, MO_RELAXED);
        if (r < 0) {
            if (errno == EINTR) continue;
            KV_ERROR("platform", "the socket watch stops: poll failed (%d)", errno);
            return;
        }
#endif
        if (fds[0].revents) {
            char buf[64];
            while (read(w.ctl[0], buf, sizeof buf) > 0) {}
        }
        bool woke = false;
        u64 at = atomic_load(&w.s->wait_returns, MO_ACQUIRE);
        os_mutex_lock(&w.lock);
        for (u32 k = 1; k < n; ++k) {
            if (!fds[k].revents) continue;
            // Readable, closed or gone: the loop's pass finds out which. Left out till rearmed.
            for (u32 i = 0; i < w.count; ++i)
                if ((int)os_handle_value(w.list[i].fd) == fds[k].fd && w.list[i].armed) {
                    w.list[i].armed = false;
                    w.list[i].fired_at = at;
                    w.fired = true;
                    woke = true;
                }
        }
        os_mutex_unlock(&w.lock);
        if (woke) platform_wake_state(*w.s);
    }
}

} // namespace

bool wake_watch_supported() { return true; }
#if defined(__APPLE__)
bool wake_watch_writes() { return false; } // kevent's EVFILT_WRITE: written for in slice 8
#else
bool wake_watch_writes() { return true; }
#endif
// poll takes whatever is a descriptor that becomes readable, a child's exit (a pidfd, a
// kqueue) among them; a file on a disk always is, so never.
bool wake_watch_takes(OsKind k) { return k == OsKind::Socket || k == OsKind::Pipe || k == OsKind::Notify || k == OsKind::Process || k == OsKind::Ring; }

bool wake_watch_readable(Handle h) {
    if (!wake_watch_takes(os_handle_kind(h))) return false;
    i64 v = os_handle_value(h);
    if (v < 0) return false;
    struct pollfd p = {(int)v, POLLIN, 0};
    return poll(&p, 1, 0) > 0 && p.revents != 0; // data, a connection, or the end
}

WakeWatch* wake_watch_create(PlatformState& s) {
    WakeWatch* w = mem_push<WakeWatch>();
    if (!w) { KV_ERROR("platform", "the socket watch has no memory"); return nullptr; }
    w->s = &s;
    os_mutex_init(&w->lock);
    if (pipe(w->ctl) != 0) {
        KV_ERROR("platform", "the socket watch has no pipe (%d)", errno);
        os_mutex_destroy(&w->lock);
        mem_free(w);
        return nullptr;
    }
    for (int fd : w->ctl) {
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    return w;
}

void wake_watch_destroy(WakeWatch* w) {
    if (!w) return;
    if (w->running) {
        os_mutex_lock(&w->lock);
        w->stop = true;
        os_mutex_unlock(&w->lock);
        poke(*w);
        os_thread_join(&w->thread);
    }
    close(w->ctl[0]);
    close(w->ctl[1]);
    os_mutex_destroy(&w->lock);
    mem_free(w);
}

bool wake_watch_set(WakeWatch* w, const void* owner, const Handle* fds, const u8* wants, u32 n) {
    bool changed = false, fits = true;
    os_mutex_lock(&w->lock);
    // The owner's sockets no longer given go; those still given keep whether they are armed,
    // and take what they are wanted for now.
    for (u32 i = 0; i < w->count;) {
        WakeWatch::Entry& e = w->list[i];
        bool kept = false;
        u8 want = 0;
        if (e.owner == owner)
            for (u32 k = 0; k < n; ++k) if (fds[k] == e.fd) { kept = true; want |= wants ? wants[k] : kPlatformRead; }
        if (kept && want != e.want) { e.want = want; changed = true; }
        if (e.owner != owner || kept) { ++i; continue; }
        e = w->list[--w->count];
        changed = true;
    }
    for (u32 k = 0; k < n; ++k) {
        if (!os_handle_open(fds[k])) continue;
        bool have = false;
        for (u32 i = 0; i < w->count; ++i) if (w->list[i].owner == owner && w->list[i].fd == fds[k]) have = true;
        if (have) continue;
        if (w->count == kMaxWatched) { fits = false; continue; }
        w->list[w->count++] = WakeWatch::Entry{owner, fds[k], true, os_handle_kind(fds[k]) == OsKind::Process, wants ? wants[k] : kPlatformRead, 0};
        changed = true;
    }
    bool start = !w->running && w->count;
    os_mutex_unlock(&w->lock);
    if (start) {
        if (os_thread_start(&w->thread, watch_main, w, "watch")) w->running = true;
        else { KV_ERROR("platform", "the socket watch's thread did not start"); return false; }
    } else if (changed && w->running) {
        poke(*w);
    }
    return fits;
}

u64 wake_watch_passes(WakeWatch* w) { return w ? atomic_load(&w->passes, MO_RELAXED) : 0; }

void wake_watch_rearm(WakeWatch* w, u64 returned) {
    os_mutex_lock(&w->lock);
    bool again = false;
    if (w->fired) {
        w->fired = false;
        for (u32 i = 0; i < w->count; ++i) {
            WakeWatch::Entry& e = w->list[i];
            if (e.armed || e.once) continue;
            if (e.fired_at < returned) { e.armed = true; again = true; }
            else w->fired = true; // fired since the last wait returned: unread yet, the next wait's
        }
    }
    os_mutex_unlock(&w->lock);
    if (again) poke(*w);
}

} // namespace kv
