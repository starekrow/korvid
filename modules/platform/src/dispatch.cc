// Korvid platform: the dispatcher (dispatch.h). An epoll per platform and an eventfd in it.
// The registrations are level-triggered and stay put: a handle that stirred is reported by
// every wait until someone reads it, which is what the loop wants on its own thread. Each
// handle is held once, with a count of the owners that gave it; a child's exit (a pidfd)
// is held one-shot, since it stays readable for good once it has happened.
#include "dispatch.h"
#include "os_handle_table.h"
#include "korvid/core/array.h"
#include "korvid/core/atomic.h"
#include "korvid/core/log.h"
#include "korvid/core/os_thread.h"

#if KV_PLATFORM_DISPATCH

#include <errno.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#ifndef __NR_epoll_pwait2
#define __NR_epoll_pwait2 441 // the same on every architecture: bionic's headers before API 35 lack it
#endif

namespace kv {

struct Dispatch {
    Allocator* alloc = nullptr;
    int ep    = -1;      // the inner epoll: the handles, and the eventfd while there is no window
    int outer = -1;      // the outer: the eventfd and the inner
    int efd   = -1;
    Handle inner_handle; // ep as a handle, for the watch thread (dispatch_handle)
    bool window = false; // dispatch_window's
    // What the epoll holds, under `lock`: the loop's thread changes it, and os_handle_release
    // (any thread) takes a closed handle out. `always`: refused by the epoll for being always
    // ready (EPERM: a regular file, /dev/null), reported by every wait instead. `gone`: closed,
    // out of the epoll already, held only till its owners let it go.
    struct Reg { Handle h; i64 fd; u32 refs; u8 want; bool always; bool gone; };
    struct Use { const void* owner; Handle h; u8 want; };
    OsMutex     lock;
    Array<Reg>  regs;
    Array<Use>  uses;
    u32         always = 0;  // regs with `always`, not gone
    Array<Handle> stirred;   // the last wait's; the loop's thread alone
};

namespace {

constexpr int kEvents = 64; // a wait takes this many at most; the rest are the next wait's, level-triggered
constexpr u64 kInner  = 1;  // the outer's event for the inner epoll (the eventfd's is 0, the null handle)

// Every live dispatcher, for os_handle_release's hook. Its lock is taken before any
// dispatcher's own, never after.
pthread_mutex_t g_live_lock = PTHREAD_MUTEX_INITIALIZER;
Dispatch*       g_live[64];
u32             g_live_n = 0;
u32             g_force_ms = 0;   // atomic: dispatch_force_ms
u32             g_no_pwait2 = 0;  // atomic: the kernel answered ENOSYS (before 5.11)

Dispatch::Reg* find(Dispatch& d, Handle h) {
    for (Dispatch::Reg& r : d.regs) if (r.h == h) return &r;
    return nullptr;
}

// os_handle_release's hook: out of every epoll that holds it, before the descriptor closes.
void released(Handle h, i64 os) {
    pthread_mutex_lock(&g_live_lock);
    for (u32 i = 0; i < g_live_n; ++i) {
        Dispatch& d = *g_live[i];
        os_mutex_lock(&d.lock);
        Dispatch::Reg* r = find(d, h);
        if (r && !r->gone) {
            if (r->always) --d.always;
            else epoll_ctl(d.ep, EPOLL_CTL_DEL, (int)os, nullptr);
            r->gone = true;
        }
        os_mutex_unlock(&d.lock);
    }
    pthread_mutex_unlock(&g_live_lock);
}

u32 events_for(Handle h, u8 want) {
    u32 ev = 0;
    if (want & kPlatformRead) ev |= EPOLLIN;
    if (want & kPlatformWrite) ev |= EPOLLOUT;
    if (os_handle_kind(h) == OsKind::Process) ev |= EPOLLONESHOT; // heard once: it stays readable for good
    return ev;
}

// What the owners of `r` want between them, given to the epoll if it changed.
void rewant(Dispatch& d, Dispatch::Reg& r) {
    u8 want = 0;
    for (const Dispatch::Use& u : d.uses) if (u.h == r.h) want |= u.want;
    if (!want || want == r.want) return;
    r.want = want;
    if (r.gone || r.always) return;
    epoll_event ev{};
    ev.events   = events_for(r.h, want);
    ev.data.u64 = r.h.bits;
    epoll_ctl(d.ep, EPOLL_CTL_MOD, (int)r.fd, &ev);
}

// One more owner of `h`; added to the epoll if it is the first. False if the epoll refused
// it for a reason other than its being closed or always ready.
bool ref(Dispatch& d, Handle h, u8 want) {
    if (Dispatch::Reg* r = find(d, h)) { ++r->refs; return true; }
    // Flagged before its value is read: a close from here on calls the hook, which waits
    // for this lock and then takes it out.
    os_handle_set_flag(h, kOsDispatched, true);
    i64 fd = os_handle_value(h);
    if (fd < 0) return true; // closed meanwhile: nothing to hold
    Dispatch::Reg reg{h, fd, 1, want, false, false};
    epoll_event ev{};
    ev.events   = events_for(h, want);
    ev.data.u64 = h.bits;
    if (epoll_ctl(d.ep, EPOLL_CTL_ADD, (int)fd, &ev) != 0) {
        int why = errno;
        if (why == EBADF) return true; // closed between its value and the add
        if (why != EPERM) {
            KV_ERROR("platform", "the dispatcher could not watch a %s (epoll_ctl: %d)", os_kind_name(os_handle_kind(h)), why);
            return false;
        }
        reg.always = true; // poll would call it readable at every look: so does every wait
        ++d.always;
    } else if (os_handle_value(h) != fd) {
        // Closed after its value was read, before the flag was seen: out again, by the same
        // number, which nothing else of this epoll's can have taken (adds are under this lock).
        epoll_ctl(d.ep, EPOLL_CTL_DEL, (int)fd, nullptr);
        reg.gone = true;
    }
    d.regs.push(reg);
    return true;
}

// One fewer owner of `h`; out of the epoll with the last.
void unref(Dispatch& d, Handle h) {
    Dispatch::Reg* r = find(d, h);
    if (!r) return;
    if (--r->refs) { rewant(d, *r); return; }
    if (!r->gone) {
        if (r->always) --d.always;
        else epoll_ctl(d.ep, EPOLL_CTL_DEL, (int)r->fd, nullptr);
    }
    *r = d.regs.data[--d.regs.len];
}

} // namespace

Dispatch* dispatch_create(Allocator* alloc) {
    int ep = epoll_create1(EPOLL_CLOEXEC);
    int outer = epoll_create1(EPOLL_CLOEXEC);
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    auto fail = [&](const char* what) -> Dispatch* {
        KV_ERROR("platform", "the dispatcher: %s (%d)", what, errno);
        if (efd >= 0) close(efd);
        if (outer >= 0) close(outer);
        if (ep >= 0) close(ep);
        return nullptr;
    };
    if (ep < 0 || outer < 0) return fail("no epoll");
    if (efd < 0) return fail("no eventfd");
    epoll_event ev{};
    ev.events   = EPOLLIN;
    ev.data.u64 = 0; // the null handle: the wake
    if (epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev) != 0 || epoll_ctl(outer, EPOLL_CTL_ADD, efd, &ev) != 0) return fail("the eventfd could not be watched");
    ev.data.u64 = kInner;
    if (epoll_ctl(outer, EPOLL_CTL_ADD, ep, &ev) != 0) return fail("the inner epoll could not be nested");
    pthread_mutex_lock(&g_live_lock);
    if (g_live_n == KV_COUNTOF(g_live)) {
        pthread_mutex_unlock(&g_live_lock);
        return fail("64 dispatchers at once: no more");
    }
    Dispatch* d = mem_push<Dispatch>();
    if (!d) {
        pthread_mutex_unlock(&g_live_lock);
        return fail("no memory");
    }
    d->alloc = alloc;
    d->ep = ep;
    d->outer = outer;
    d->efd = efd;
    d->inner_handle = os_handle_make(OsKind::Notify, ep, "the dispatcher's epoll");
    d->regs.alloc = d->uses.alloc = alloc;
    d->stirred.alloc = alloc;
    os_mutex_init(&d->lock);
    g_live[g_live_n++] = d;
    pthread_mutex_unlock(&g_live_lock);
    os_handle_set_release_hook(released);
    return d;
}

void dispatch_destroy(Dispatch* d) {
    if (!d) return;
    pthread_mutex_lock(&g_live_lock);
    for (u32 i = 0; i < g_live_n; ++i)
        if (g_live[i] == d) { g_live[i] = g_live[--g_live_n]; break; }
    pthread_mutex_unlock(&g_live_lock);
    os_handle_release(d->inner_handle);
    close(d->efd);
    close(d->outer);
    close(d->ep); // what it held goes with it
    d->regs.free();
    d->uses.free();
    d->stirred.free();
    os_mutex_destroy(&d->lock);
    mem_free(d);
}

bool dispatch_set(Dispatch* d, const void* owner, const Handle* handles, const u8* wants, u32 n) {
    bool ok = true;
    os_mutex_lock(&d->lock);
    // What the owner no longer gives goes; what it still gives takes what it wants now
    // (joined over the handle's places in the list, should it be there twice).
    for (u32 i = 0; i < d->uses.len;) {
        Dispatch::Use& u = d->uses.data[i];
        bool kept = false;
        u8 want = 0;
        if (u.owner == owner)
            for (u32 k = 0; k < n; ++k)
                if (handles[k] == u.h) { kept = true; want |= wants ? wants[k] : kPlatformRead; }
        if (u.owner != owner) { ++i; continue; }
        if (kept) { u.want = want; ++i; continue; }
        Handle h = u.h;
        d->uses.data[i] = d->uses.data[--d->uses.len];
        unref(*d, h);
    }
    // What it gives that it did not, once each.
    for (u32 k = 0; k < n; ++k) {
        if (!os_handle_open(handles[k])) continue;
        u8 want = wants ? wants[k] : kPlatformRead;
        bool have = false;
        for (const Dispatch::Use& u : d->uses) if (u.owner == owner && u.h == handles[k]) { have = true; break; }
        if (have) continue;
        if (!ref(*d, handles[k], want)) { ok = false; continue; }
        d->uses.push(Dispatch::Use{owner, handles[k], want});
    }
    // Every handle it gives: what its owners want between them.
    for (u32 k = 0; k < n; ++k)
        if (Dispatch::Reg* r = find(*d, handles[k])) rewant(*d, *r);
    os_mutex_unlock(&d->lock);
    return ok;
}

void dispatch_wake(Dispatch* d) {
    u64 one = 1;
    ssize_t r = write(d->efd, &one, sizeof one); // EAGAIN only at a count near 2^64
    (void)r;
}

namespace {
// One wait on `ep`: epoll_pwait2, or epoll_wait rounded up on a kernel before 5.11. The
// events in `ev`, their count returned (0 on EINTR: the caller's loop asks again).
int wait_on(int ep, epoll_event* ev, f64 seconds) {
    int n = -1;
    if (!atomic_load(&g_force_ms, MO_RELAXED) && !atomic_load(&g_no_pwait2, MO_RELAXED)) {
        struct timespec ts;
        ts.tv_sec  = (time_t)seconds;
        ts.tv_nsec = (long)((seconds - (f64)ts.tv_sec) * 1e9);
        if (ts.tv_nsec > 999999999L) ts.tv_nsec = 999999999L;
        n = (int)syscall(__NR_epoll_pwait2, ep, ev, kEvents, &ts, nullptr, 0);
        if (n < 0 && errno == ENOSYS) atomic_store(&g_no_pwait2, 1u, MO_RELAXED); // the kernel is before 5.11: milliseconds from now on
        else goto got;
    }
    {
        // Rounded up: a wait is never cut short.
        f64 ms = seconds * 1000.0;
        int whole = (int)ms;
        if ((f64)whole < ms) ++whole;
        n = epoll_wait(ep, ev, kEvents, whole);
    }
got:
    return n < 0 ? 0 : n;
}

// The events of a wait on the inner, or on the outer: the eventfd drained, the inner
// looked into when the outer says it has something, each handle to `stirred`.
void take(Dispatch& d, const epoll_event* ev, int n, bool* woke) {
    for (int i = 0; i < n; ++i) {
        if (ev[i].data.u64 == 0) {
            u64 count;
            ssize_t r = read(d.efd, &count, sizeof count); // drained: the next wake writes again
            (void)r;
            *woke = true;
            continue;
        }
        if (ev[i].data.u64 == kInner) {
            epoll_event inner[kEvents];
            take(d, inner, wait_on(d.ep, inner, 0.0), woke);
            continue;
        }
        d.stirred.push(Handle{ev[i].data.u64});
    }
}
} // namespace

u32 dispatch_wait(Dispatch* d, f64 seconds, bool* woke) {
    d->stirred.clear();
    if (seconds < 0.0) seconds = 0.0;
    if (seconds > 86400.0) seconds = 86400.0;
    if (d->always) seconds = 0.0; // an always-ready handle: a look, as poll gave
    epoll_event ev[kEvents];
    // With no window, the inner: the eventfd is in it. Under one, the outer, which has the
    // eventfd the inner no longer does.
    take(*d, ev, wait_on(d->window ? d->outer : d->ep, ev, seconds), woke);
    if (d->always) {
        os_mutex_lock(&d->lock);
        for (const Dispatch::Reg& r : d->regs) if (r.always && !r.gone) d->stirred.push(r.h);
        os_mutex_unlock(&d->lock);
    }
    return d->stirred.len;
}

Span<const Handle> dispatch_stirred(Dispatch* d) { return d->stirred.span(); }

u32 dispatch_look(Dispatch* d) {
    d->stirred.clear();
    epoll_event ev[kEvents];
    bool woke = false;
    take(*d, ev, wait_on(d->ep, ev, 0.0), &woke);
    if (d->always) {
        os_mutex_lock(&d->lock);
        for (const Dispatch::Reg& r : d->regs) if (r.always && !r.gone) d->stirred.push(r.h);
        os_mutex_unlock(&d->lock);
    }
    return d->stirred.len;
}

void dispatch_window(Dispatch* d, bool on) {
    if (on == d->window) return;
    d->window = on;
    epoll_event ev{};
    ev.events   = EPOLLIN;
    ev.data.u64 = 0;
    // Out of the inner under a window, so the inner's descriptor is readable only when a
    // handle is: the watch thread polls it, and a wake is the waiter's to carry.
    epoll_ctl(d->ep, on ? EPOLL_CTL_DEL : EPOLL_CTL_ADD, d->efd, on ? nullptr : &ev);
}

Handle dispatch_handle(Dispatch* d) { return d->inner_handle; }

u32 dispatch_held(Dispatch* d) {
    os_mutex_lock(&d->lock);
    u32 n = 0;
    for (const Dispatch::Reg& r : d->regs) if (!r.gone) ++n;
    os_mutex_unlock(&d->lock);
    return n;
}

void dispatch_force_ms(bool on) { atomic_store(&g_force_ms, on ? 1u : 0u, MO_RELAXED); }

u8 dispatch_want(Dispatch* d, Handle h) {
    os_mutex_lock(&d->lock);
    Dispatch::Reg* r = find(*d, h);
    u8 w = r && !r->gone ? r->want : 0;
    os_mutex_unlock(&d->lock);
    return w;
}

} // namespace kv

#else // no dispatcher here: the platform waits on its event, its handles the watch thread's (slice 8)

namespace kv {
Dispatch*          dispatch_create(Allocator*) { return nullptr; }
void               dispatch_destroy(Dispatch*) {}
bool               dispatch_set(Dispatch*, const void*, const Handle*, const u8*, u32) { return false; }
void               dispatch_wake(Dispatch*) {}
u32                dispatch_wait(Dispatch*, f64, bool*) { return 0; }
Span<const Handle> dispatch_stirred(Dispatch*) { return Span<const Handle>(); }
u32                dispatch_look(Dispatch*) { return 0; }
void               dispatch_window(Dispatch*, bool) {}
Handle             dispatch_handle(Dispatch*) { return Handle{}; }
u32                dispatch_held(Dispatch*) { return 0; }
u8                 dispatch_want(Dispatch*, Handle) { return 0; }
void               dispatch_force_ms(bool) {}
} // namespace kv

#endif
