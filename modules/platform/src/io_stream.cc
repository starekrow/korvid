// Korvid platform: providers on the I/O queue, and streams (io_provider.h, net slice 2 Q1
// and Q2). A provider's request is an IoEntry like a task's, its completion the same
// io_complete; what is its own is the count it holds and its callbacks. A stream is one
// block (two rings and their counters) that two threads share without a lock: each ring
// has one writer and one reader, whose positions only grow, so what is queued is the
// difference and each side owns one of the two. Whether the other side must be told (a
// write into an `out` the backend sleeps on, a read that makes room in a full `in`) is a
// flag the waiting side raises before it looks once more: a store and a load each way,
// sequentially consistent, so neither a byte nor a wake is lost between them.
#include "korvid/platform/io_provider.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "io_internal.h"
#include <new>
#include <string.h>

namespace kv {

// ---- Providers ------------------------------------------------------------------------------

namespace {
constexpr u32 kGone = 0xFF; // an entry whose provider was removed: counted, served by nobody
}

struct IoProviderSlot {
    IoProvider p;
    bool       used;
    u32        live; // entries it holds: out, and completed and unreaped
    char       name[24];
};

struct IoProviders {
    IoProviderSlot at[kIoProviders];
    OsMutex        wake_lock; // set_wake's two values, read together from a provider's thread
};

namespace {

IoProviderSlot* slot_of(IoQueue& q, u32 id) {
    if (!q.providers || id == 0 || id > kIoProviders) return nullptr;
    IoProviderSlot& s = q.providers->at[id - 1];
    return s.used ? &s : nullptr;
}

} // namespace

u32 io_provider_add(IoQueue& q, const IoProvider& p) {
    if (!q.entries || !p.pump || p.requests == 0 || p.requests > kIoProviderRequests) return 0;
    if (!q.providers) {
        q.providers = (IoProviders*)mem_alloc(sizeof(IoProviders));
        if (!q.providers) return 0;
        memset((void*)q.providers, 0, sizeof(IoProviders));
        os_mutex_init(&q.providers->wake_lock);
    }
    for (u32 i = 0; i < kIoProviders; ++i) {
        IoProviderSlot& s = q.providers->at[i];
        if (s.used) continue;
        s = IoProviderSlot{};
        s.p = p;
        s.used = true;
        format(s.name, sizeof s.name, "%s", p.name ? p.name : "");
        s.p.name = s.name;
        return i + 1;
    }
    KV_ERROR("io", "provider '%s': there are %u already", p.name ? p.name : "", kIoProviders);
    return 0;
}

void io_provider_remove(IoQueue& q, u32 provider) {
    IoProviderSlot* s = slot_of(q, provider);
    if (!s) return;
    if (s->p.stop) s->p.stop(s->p.user);
    // What it still had out completes Cancelled; what it holds (out or unreaped) is nobody's.
    for (u32 i = 0; i < q.entries->len; ++i) {
        if (!q.entries->is_alive(i)) continue;
        IoEntry& e = q.entries->items[i];
        if (e.provider != provider) continue;
        if (e.status == IoStatus::Pending) {
            IoCompletion c{};
            c.request = q.entries->handle_at(i);
            c.status = IoStatus::Cancelled;
            c.error = Err::Cancelled;
            io_provider_complete(q, c);
        }
        // A drain's completion is gone with its entry; the rest wait to be reaped.
        if (q.entries->is_alive(i) && q.entries->items[i].provider == provider) q.entries->items[i].provider = (u8)kGone;
    }
    s->used = false;
}

Handle io_provider_begin(IoQueue& q, u32 provider, const char* what, IoPriority priority, u64 user, const void* owner) {
    IoProviderSlot* s = slot_of(q, provider);
    if (!s) return Handle{};
    if (s->live >= s->p.requests) {
        KV_ERROR("io", "%s: %u requests held already: queue full for it", s->name, s->live);
        return Handle{};
    }
    IoEntry e{};
    if (what) e.path.set(what);
    e.priority = priority;
    e.status = IoStatus::Pending;
    e.user = user;
    e.owner = owner;
    e.sequence = q.next_sequence++;
    e.fd = Handle{};
    e.in_flight = true; // the provider has it; nothing of the ring's applies
    e.provider = (u8)provider;
    Handle h = q.entries->create(e);
    if (h.is_null()) { e.path.free(); KV_ERROR("io", "%s: queue full", s->name); return h; }
    ++s->live;
    ++q.provider_live;
    ++q.providers_pending;
    io_owner_took(q, owner);
    return h;
}

bool io_provider_complete(IoQueue& q, const IoCompletion& done) {
    IoEntry* e = q.entries ? q.entries->get(done.request) : nullptr;
    if (!e || !e->provider || e->status != IoStatus::Pending) return false;
    IoCompletion c = done;
    c.user = e->user;
    e->status = c.status == IoStatus::Pending ? IoStatus::Done : c.status;
    c.status = e->status;
    e->in_flight = false;
    --q.providers_pending;
    io_complete(q, c);
    return true;
}

void io_provider_wake(IoQueue& q) {
    if (!q.providers) return;
    os_mutex_lock(&q.providers->wake_lock);
    void (*fn)(void*) = q.wake_fn;
    void* user = q.wake_user;
    os_mutex_unlock(&q.providers->wake_lock);
    if (fn) fn(user);
}

// The queue's side (io_internal.h).

void io_providers_lock_wake(IoQueue& q, bool lock) {
    if (!q.providers) return;
    if (lock) os_mutex_lock(&q.providers->wake_lock); else os_mutex_unlock(&q.providers->wake_lock);
}

void io_providers_pump(IoQueue& q) {
    if (!q.providers) return;
    for (u32 i = 0; i < kIoProviders; ++i) {
        IoProviderSlot& s = q.providers->at[i];
        if (s.used) s.p.pump(s.p.user, q);
    }
}

bool io_providers_cancel(IoQueue& q, Handle h, IoEntry& e) {
    if (e.provider == kGone) return false;
    IoProviderSlot* s = slot_of(q, e.provider);
    return s && s->p.cancel ? s->p.cancel(s->p.user, h) : false;
}

void io_providers_owner_gone(IoQueue& q, const void* owner) {
    if (!q.providers) return;
    for (u32 i = 0; i < kIoProviders; ++i) {
        IoProviderSlot& s = q.providers->at[i];
        if (s.used && s.p.owner_gone) s.p.owner_gone(s.p.user, owner);
    }
}

void io_providers_entry_gone(IoQueue& q, Handle h, const IoEntry& e) {
    if (!e.provider) return;
    --q.provider_live;
    if (e.provider == kGone) return;
    IoProviderSlot* s = slot_of(q, e.provider);
    if (!s) return;
    --s->live;
    if (s->p.taken && e.status != IoStatus::Pending) s->p.taken(s->p.user, h);
}

u32 io_providers_capacity(const IoQueue& q) {
    u32 n = 0;
    if (q.providers)
        for (const IoProviderSlot& s : q.providers->at) if (s.used) n += s.p.requests;
    return n;
}

void io_providers_free(IoQueue& q) {
    if (!q.providers) return;
    for (u32 i = 0; i < kIoProviders; ++i) {
        IoProviderSlot& s = q.providers->at[i];
        if (s.used && s.p.stop) s.p.stop(s.p.user);
        s.used = false;
    }
    os_mutex_destroy(&q.providers->wake_lock);
    mem_free(q.providers);
    q.providers = nullptr;
    q.providers_pending = 0;
}

// ---- Streams --------------------------------------------------------------------------------

// One of a stream's two queues.
// A queue's bytes: `cap` of them, a power of nothing in particular. A queue starts small
// and is given a bigger one as it fills, up to its limit (Decided 6): the old one stays
// until its reader cannot be in it.
// The bytes start a cache line in, on a cache line: copies into and out of a queue that
// starts 8 bytes off one ran at a third of the speed (sockit2m's `stream splice`, 170 MB/s
// against 490).
struct IoBuf {
    u32 cap;
    u8  pad[60];
    u8  data[1];
};
static_assert(__builtin_offsetof(IoBuf, data) == 64, "a queue's bytes start on a cache line");

struct IoByteRing {
    IoBuf* buf;   // the bytes now (atomic): swapped by its writer as it grows
    u32 cap;      // buf's cap (atomic), for whoever may not look in buf
    u32 limit;    // the most it grows to
    u32 high;     // the most it has held: written by its writer, read by anyone (atomic)
    u64 head;     // read so far: its reader's (atomic)
    u64 tail;     // written so far: its writer's (atomic)
};


namespace {

// Backend's flags.
constexpr u32 kEnded  = 1;
constexpr u32 kFailed = 2;
constexpr u32 kGoneB  = 4; // released by the backend
constexpr u32 kFailLate = 8; // failed in order: read gives what is queued, then the failure
// A splice's (`spliced`).
constexpr u32 kSplicedFrom = 1;
constexpr u32 kSplicedTo   = 2;
// A lend's (`lent`), past the ways (kIoLendRead, kIoLendWrite): it is out.
constexpr u32 kLentOut = 4;
// What a side waits for (`want`).
constexpr u32 kWantOut  = 1; // the backend: bytes in `out`
constexpr u32 kWantRoom = 2; // the backend: room in `in`

// Bits set and cleared by a read-modify-write: core has add and subtract, not or and and.
u32 bits_or(u32* p, u32 v, MemOrder o) {
    u32 was = atomic_load(p, MO_RELAXED);
    while (!atomic_compare_exchange(p, &was, was | v, false, o, MO_RELAXED)) {}
    return was;
}
u32 bits_and(u32* p, u32 v, MemOrder o) {
    u32 was = atomic_load(p, MO_RELAXED);
    while (!atomic_compare_exchange(p, &was, was & v, false, o, MO_RELAXED)) {}
    return was;
}


constexpr u32 kStartCap = 4096; // what a queue starts with: an idle stream holds this much each way

IoBuf* buf_new(u32 cap) {
    IoBuf* b = (IoBuf*)mem_alloc_aligned(64 + cap, 64);
    if (b) { b->cap = cap; }
    return b;
}
void buf_free(IoBuf* b) { if (b) mem_free(b); }

// Copies `n` bytes into a buffer at the ring's position `at`, wrapping.
void ring_put(IoBuf* b, u64 at, const u8* src, u32 n) {
    u32 i = (u32)(at % b->cap);
    u32 first = b->cap - i < n ? b->cap - i : n;
    memcpy(b->data + i, src, first);
    if (n > first) memcpy(b->data, src + first, n - first);
}

void ring_get(const IoBuf* b, u64 at, u8* dst, u32 n) {
    u32 i = (u32)(at % b->cap);
    u32 first = b->cap - i < n ? b->cap - i : n;
    memcpy(dst, b->data + i, first);
    if (n > first) memcpy(dst + first, b->data, n - first);
}

// A bigger buffer with what is queued in [head, tail) at the same positions: what a reader
// that is still in the old one, from `head` on, would find in either.
IoBuf* buf_grown(const IoBuf* old, u64 head, u64 tail, u32 cap) {
    IoBuf* b = buf_new(cap);
    if (!b) return nullptr;
    u8 chunk[4096];
    for (u64 p = head; p < tail;) {
        u32 k = tail - p < sizeof chunk ? (u32)(tail - p) : (u32)sizeof chunk;
        ring_get(old, p, chunk, k);
        ring_put(b, p, chunk, k);
        p += k;
    }
    return b;
}

} // namespace


struct IoStream {
    const IoStreamOps* ops;
    void*  ops_user;
    void*  user;
    IoByteRing in, out;
    u32    backend;  // kEnded, kFailed, kGoneB (atomic)
    u32    holder;   // kIoStreamShut, kIoStreamClosed (atomic)
    u32    want;     // kWantOut, kWantRoom (atomic)
    u32    poked;    // the holder poked since the backend last took it (atomic; io_stream_take_poke)
    i32    error;    // set before kFailed (atomic)
    u32    refs;     // the backend's and the holder's (atomic)
    // Growing (Decided 6). `in`: the backend's to grow; the holder's reads count `read_gen`
    // (odd while one is in the buffer), so a buffer swapped out is freed once none can be.
    // `out`: the holder's to grow, from a buffer the backend offers, never allocating; the
    // one it leaves is the backend's to free.
    u32    read_gen;     // atomic
    IoBuf* in_old;       // the backend's: swapped out, waiting for the holder's read to leave it
    u32    in_old_gen;
    IoBuf* out_offer;    // atomic: the backend's offer of a bigger `out`
    u32    out_offer_cap; // atomic: that offer's cap, for io_stream_hold_room: the backend may take the offer back and free it while the holder looks
    IoBuf* out_old;      // atomic: what the holder swapped out, for the backend to free
    u64    out_seen;     // the backend's: `out`'s tail when it last looked, to see it is written
    u32    grow_asked;   // atomic: the holder was refused for want of room: what it needed held, to offer
    u32    spliced;  // kSplicedFrom, kSplicedTo (atomic): the holder's read or write is the backend's
    // A lend (io_stream_lend): the ways lent (atomic), and the borrower's wake, which a
    // backend calls in place of its queue's while it is set (atomic; set and cleared by the
    // handle's thread, called from the backend's).
    u32    lent;
    void (*wake)(void*);
    void*  wake_user;
    // The holder's, whichever thread holds it: atomic, for stream_info on the handle's thread
    // while a borrower holds it.
    u64    refused;
    u32    read_end;
    u32    read_failed; // read has said -1 for the failure
};

struct IoStreamSlot {
    IoStream*   s;
    const void* owner;
};

namespace {

void stream_unref(IoStream* s) {
    if (atomic_sub_fetch(&s->refs, 1u, MO_ACQ_REL) != 0) return;
    buf_free(s->in.buf);
    buf_free(s->out.buf);
    buf_free(s->in_old);
    buf_free(s->out_offer);
    buf_free(s->out_old);
    mem_free(s);
}

// The backend's, as `in`'s writer: a buffer swapped out is freed once the holder's read
// cannot be in it. True when none waits.
bool in_old_free(IoStream* s) {
    if (!s->in_old) return true;
    if (atomic_load(&s->read_gen, MO_SEQ_CST) == s->in_old_gen) return false; // the read that was in it has not left
    buf_free(s->in_old);
    s->in_old = nullptr;
    return true;
}

// The backend's, as `in`'s writer: a bigger `in`, when it is short of `want` free and
// below its limit. False when it cannot grow now (at the limit, no memory, or the last
// buffer swapped out still has a reader).
bool in_grow(IoStream* s, u32 want) {
    IoByteRing& r = s->in;
    u32 cap = atomic_load(&r.cap, MO_RELAXED);
    if (cap >= r.limit || !in_old_free(s)) return false;
    u64 head = atomic_load(&r.head, MO_ACQUIRE);
    u32 used = (u32)(r.tail - head);
    u32 grown = cap;
    while (grown - used < want && grown < r.limit) grown = grown * 2 > r.limit ? r.limit : grown * 2;
    if (grown == cap) return false;
    IoBuf* old = atomic_load(&r.buf, MO_RELAXED);
    IoBuf* b = buf_grown(old, head, r.tail, grown);
    if (!b) return false;
    atomic_store(&r.buf, b, MO_SEQ_CST);
    atomic_store(&r.cap, grown, MO_RELEASE);
    // Either the holder's next read sees the new buffer, or this sees its read under way.
    u32 gen = atomic_load(&s->read_gen, MO_SEQ_CST);
    if (gen & 1) { s->in_old = old; s->in_old_gen = gen; }
    else buf_free(old);
    return true;
}

// The holder tells the backend, unless the backend is gone.
void poke(IoStream* s) {
    atomic_store(&s->poked, 1u, MO_RELEASE); // on the stream, which this holder's reference keeps
    if (atomic_load(&s->backend, MO_ACQUIRE) & kGoneB) return;
    if (s->ops && s->ops->poke) s->ops->poke(s->ops_user, s);
}

void* stream_resolve(kv_handle h, void* ctx) { return ((IoQueue*)ctx)->streams->get(Handle{h}); }

int stream_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    IoQueue& q = *(IoQueue*)ctx;
    IoStreamSlot* slot = q.streams->get(Handle{h});
    if (!slot) return format(out, cap, "stale");
    IoStream* s = slot->s;
    if (s->ops && s->ops->describe && !(atomic_load(&s->backend, MO_ACQUIRE) & kGoneB))
        return s->ops->describe(s->ops_user, s, out, (u32)cap);
    return format(out, cap, "stream");
}

IoStream* stream_at(const IoQueue& q, Handle h) {
    if (!q.streams) return nullptr;
    const IoStreamSlot* slot = q.streams->get(h);
    return slot ? slot->s : nullptr;
}

bool over(const IoStream* s, u32 backend, u32 holder) {
    return (backend & kFailed) || ((backend & kFailLate) && atomic_load(&s->read_failed, MO_RELAXED)) ||
           (atomic_load(&s->read_end, MO_RELAXED) && (holder & kIoStreamShut));
}

// The backend's: a lent stream's borrower told something changed (bytes, room, an end).
// The wake may be one a lend has just cleared, or the next one's with the last one's user:
// io_stream_lend says both must stay callable for as long as the queue lives.
void wake_borrower(IoStream* s) {
    void (*fn)(void*) = atomic_load(&s->wake, MO_ACQUIRE);
    if (fn) fn(atomic_load(&s->wake_user, MO_ACQUIRE));
}

} // namespace

IoStream* io_stream_make(u32 in_limit, u32 out_limit, const IoStreamOps* ops, void* ops_user, void* user) {
    if (!in_limit || !out_limit) return nullptr;
    IoStream* s = (IoStream*)mem_alloc(sizeof(IoStream));
    if (!s) return nullptr;
    memset((void*)s, 0, sizeof(IoStream));
    u32 in_cap = in_limit < kStartCap ? in_limit : kStartCap;
    u32 out_cap = out_limit < kStartCap ? out_limit : kStartCap;
    s->in.buf = buf_new(in_cap);
    s->out.buf = buf_new(out_cap);
    if (!s->in.buf || !s->out.buf) { buf_free(s->in.buf); buf_free(s->out.buf); mem_free(s); return nullptr; }
    s->in.cap = in_cap;
    s->in.limit = in_limit;
    s->out.cap = out_cap;
    s->out.limit = out_limit;
    s->ops = ops;
    s->ops_user = ops_user;
    s->user = user;
    s->refs = 1;
    return s;
}

void io_stream_tend(IoStream* s) {
    // What the holder swapped out of `out`, and what it left of `in`, freed.
    if (IoBuf* old = atomic_exchange(&s->out_old, (IoBuf*)nullptr, MO_ACQ_REL)) buf_free(old);
    in_old_free(s);
    // An offer for `out`, while it is below its limit and in use: written since the last look,
    // or the holder was refused for want of room.
    IoByteRing& r = s->out;
    u32 cap = atomic_load(&r.cap, MO_ACQUIRE);
    u64 tail = atomic_load(&r.tail, MO_ACQUIRE);
    u32 need = atomic_exchange(&s->grow_asked, 0u, MO_ACQ_REL);
    bool asked = need != 0;
    bool written = tail != s->out_seen;
    s->out_seen = tail;
    // An offer no bigger than what `out` has now (made from a cap read as the holder adopted
    // the last one), or short of what was asked, is taken back: it would stand in the way.
    IoBuf* offer = atomic_load(&s->out_offer, MO_ACQUIRE);
    if (offer && (offer->cap <= cap || offer->cap < need)) {
        if (IoBuf* back = atomic_exchange(&s->out_offer, (IoBuf*)nullptr, MO_ACQ_REL)) {
            atomic_store(&s->out_offer_cap, 0u, MO_RELEASE);
            buf_free(back);
        }
        offer = nullptr;
    }
    if (cap >= r.limit || offer || (!asked && !written)) return;
    u32 grown = cap * 2 > r.limit ? r.limit : cap * 2;
    while (grown < need && grown < r.limit) grown = grown * 2 > r.limit ? r.limit : grown * 2; // refused: enough for what was asked
    if (IoBuf* b = buf_new(grown)) {
        atomic_store(&s->out_offer_cap, b->cap, MO_RELEASE); // before the offer: a holder that sees it sees its cap
        atomic_store(&s->out_offer, b, MO_RELEASE);
    }
}

void* io_stream_user(const IoStream* s) { return s->user; }

bool io_stream_is(const IoStream* s, const IoStreamOps* ops) { return s && s->ops == ops; }

u32 io_stream_in_room(const IoStream* s) {
    // What it will take, growing as it goes: the limit, less what is unread.
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    return s->in.limit - (u32)(s->in.tail - head);
}

u32 io_stream_fill(IoStream* s, const void* data, u32 size, bool* was_empty) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    u32 used = (u32)(s->in.tail - head);
    if (size > atomic_load(&s->in.cap, MO_RELAXED) - used) in_grow(s, size);
    u32 room = atomic_load(&s->in.cap, MO_RELAXED) - used;
    u32 n = size < room ? size : room;
    if (was_empty) *was_empty = used == 0 && n > 0;
    if (!n) return 0;
    ring_put(atomic_load(&s->in.buf, MO_RELAXED), s->in.tail, (const u8*)data, n);
    atomic_store(&s->in.tail, s->in.tail + n, MO_SEQ_CST);
    if (used + n > atomic_load(&s->in.high, MO_RELAXED)) atomic_store(&s->in.high, used + n, MO_RELAXED);
    wake_borrower(s);
    return n;
}

u32 io_stream_in_span(IoStream* s, u8** data) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    u32 used = (u32)(s->in.tail - head);
    if (used == atomic_load(&s->in.cap, MO_RELAXED)) in_grow(s, 1); // full: bigger, if it may be
    IoBuf* b = atomic_load(&s->in.buf, MO_RELAXED);
    u32 room = b->cap - used;
    u32 i = (u32)(s->in.tail % b->cap);
    u32 run = b->cap - i < room ? b->cap - i : room;
    *data = b->data + i;
    return run;
}

void io_stream_in_commit(IoStream* s, u32 n, bool* was_empty) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    u32 used = (u32)(s->in.tail - head);
    if (was_empty) *was_empty = used == 0 && n > 0;
    if (!n) return;
    atomic_store(&s->in.tail, s->in.tail + n, MO_SEQ_CST);
    if (used + n > atomic_load(&s->in.high, MO_RELAXED)) atomic_store(&s->in.high, used + n, MO_RELAXED);
    wake_borrower(s);
}

bool io_stream_in_full(IoStream* s) {
    bits_or(&s->want, kWantRoom, MO_SEQ_CST);
    u64 head = atomic_load(&s->in.head, MO_SEQ_CST);
    if ((u32)(s->in.tail - head) == atomic_load(&s->in.cap, MO_RELAXED) && !in_grow(s, 1)) return true;
    bits_and(&s->want, ~kWantRoom, MO_SEQ_CST);
    return false;
}

u32 io_stream_out_queued(const IoStream* s) {
    return (u32)(atomic_load(&s->out.tail, MO_ACQUIRE) - s->out.head);
}

bool io_stream_out_idle(IoStream* s) {
    bits_or(&s->want, kWantOut, MO_SEQ_CST);
    if ((u32)(atomic_load(&s->out.tail, MO_SEQ_CST) - s->out.head) == 0) return true;
    bits_and(&s->want, ~kWantOut, MO_SEQ_CST);
    return false;
}

u32 io_stream_out_peek(const IoStream* s, const u8** data) {
    u32 queued = io_stream_out_queued(s); // the tail first, then the buffer it was written in
    const IoBuf* b = atomic_load(&s->out.buf, MO_ACQUIRE);
    u32 i = (u32)(s->out.head % b->cap);
    u32 run = b->cap - i < queued ? b->cap - i : queued;
    *data = b->data + i;
    return run;
}

void io_stream_out_consume(IoStream* s, u32 n) {
    atomic_store(&s->out.head, s->out.head + n, MO_SEQ_CST);
    if (n) wake_borrower(s);
}

void io_stream_end(IoStream* s) { bits_or(&s->backend, kEnded, MO_SEQ_CST); wake_borrower(s); }

void io_stream_fail(IoStream* s, i32 err) {
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    if (b & kFailed) return;
    if (!(b & kFailLate)) atomic_store(&s->error, err ? err : (i32)Err::Io, MO_RELAXED);
    bits_or(&s->backend, kFailed, MO_SEQ_CST);
    wake_borrower(s);
}

void io_stream_fail_in_order(IoStream* s, i32 err) {
    if (atomic_load(&s->backend, MO_ACQUIRE) & (kFailed | kFailLate)) return;
    atomic_store(&s->error, err ? err : (i32)Err::Io, MO_RELAXED);
    bits_or(&s->backend, kFailLate, MO_SEQ_CST);
    wake_borrower(s);
}

u32 io_stream_holder(const IoStream* s) { return atomic_load(&s->holder, MO_ACQUIRE); }

bool io_stream_take_poke(IoStream* s) { return atomic_exchange(&s->poked, 0u, MO_ACQ_REL) != 0; }

void io_stream_release(IoStream* s) {
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    if (!(b & (kFailed | kEnded | kFailLate))) io_stream_fail(s, Err::Cancelled);
    bits_or(&s->backend, kGoneB, MO_RELEASE);
    stream_unref(s);
}

Handle io_stream_adopt(IoQueue& q, IoStream* s, const void* owner) {
    if (!s || !q.entries) return Handle{};
    if (!q.streams) {
        q.streams = new (mem_alloc(sizeof(Pool<IoStreamSlot>))) Pool<IoStreamSlot>{};
        kv_handle_kind_desc desc{};
        desc.name     = "platform.stream";
        desc.type_key = type_key<IoStreamSlot>();
        desc.ctx      = &q;
        desc.resolve  = stream_resolve;
        desc.describe = stream_describe;
        desc.flags    = KV_HANDLE_GENERATIONAL;
        q.stream_kind = handle_kind_register(desc);
        if (q.stream_kind) q.streams->use_kind(q.stream_kind);
        MemTag tag;
        if (q.completed.alloc) tag = q.completed.alloc->tag;
        if (!q.stream_kind || !q.streams->init(1u << 16, tag)) {
            if (q.stream_kind) kv_handle_kind_unregister(q.stream_kind);
            q.streams->free();
            mem_free(q.streams);
            q.streams = nullptr;
            q.stream_kind = 0;
            return Handle{};
        }
    }
    IoStreamSlot slot{s, owner};
    Handle h = q.streams->create(slot);
    if (!h.is_null()) atomic_add_fetch(&s->refs, 1u, MO_ACQ_REL);
    return h;
}

IoStream* io_stream_of(IoQueue& q, Handle stream) { return stream_at(q, stream); }

// The queue's side (io_internal.h).

bool io_is_stream(const IoQueue& q, Handle h) { return q.streams && h.kind() == q.stream_kind && q.streams->valid(h); }

bool io_stream_unread(const IoQueue& q, Handle h) {
    IoStream* s = stream_at(q, h);
    if (!s) return false;
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    if (atomic_load(&s->lent, MO_ACQUIRE) & kIoLendRead) return false; // the borrower's to read
    if ((b & (kFailed | kFailLate)) && !atomic_load(&s->read_failed, MO_RELAXED)) return true;
    if (atomic_load(&s->in.tail, MO_ACQUIRE) != atomic_load(&s->in.head, MO_RELAXED)) return true;
    return (b & kEnded) && !atomic_load(&s->read_end, MO_RELAXED);
}

void io_streams_close(IoQueue& q, const void* owner, bool all) {
    if (!q.streams) return;
    for (u32 i = 0; i < q.streams->len; ++i) {
        if (!q.streams->is_alive(i)) continue;
        if (!all && q.streams->items[i].owner != owner) continue;
        q.close(q.streams->handle_at(i));
    }
}

void io_streams_free(IoQueue& q) {
    if (!q.streams) return;
    io_streams_close(q, nullptr, true);
    if (q.stream_kind) kv_handle_kind_unregister(q.stream_kind);
    q.streams->free();
    mem_free(q.streams);
    q.streams = nullptr;
    q.stream_kind = 0;
}

// ---- The holder ------------------------------------------------------------------------------

// The holder's, as `out`'s writer: the backend's offer taken, when it holds `need` and the
// buffer it replaces has been freed. What is queued is copied over at its positions, so the
// backend reading the old buffer finds the same bytes in either; the old one is the backend's
// to free (io_stream_tend). Nothing is allocated here.
namespace {
bool out_adopt(IoStream* s, u64 head, u32 need) {
    if (need > s->out.limit || atomic_load(&s->out_old, MO_ACQUIRE)) return false;
    IoBuf* offer = atomic_exchange(&s->out_offer, (IoBuf*)nullptr, MO_ACQ_REL);
    if (!offer) return false;
    if (offer->cap < need) { atomic_store(&s->out_offer, offer, MO_RELEASE); return false; }
    IoBuf* old = atomic_load(&s->out.buf, MO_RELAXED);
    u8 chunk[4096];
    for (u64 p = head; p < s->out.tail;) {
        u32 k = s->out.tail - p < sizeof chunk ? (u32)(s->out.tail - p) : (u32)sizeof chunk;
        ring_get(old, p, chunk, k);
        ring_put(offer, p, chunk, k);
        p += k;
    }
    atomic_store(&s->out.buf, offer, MO_RELEASE); // before any tail past this point
    atomic_store(&s->out.cap, offer->cap, MO_RELEASE);
    atomic_store(&s->out_old, old, MO_RELEASE);
    return true;
}

} // namespace

i32 io_stream_hold_read(IoStream* s, void* buf, u32 cap) {
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedFrom) return 0; // the splice reads it
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    if (b & kFailed) { atomic_store(&s->read_failed, 1u, MO_RELAXED); return -1; }
    u64 tail = atomic_load(&s->in.tail, MO_ACQUIRE);
    u64 head = s->in.head;
    u32 avail = (u32)(tail - head);
    if (avail == 0) {
        if (b & kFailLate) { atomic_store(&s->read_failed, 1u, MO_RELAXED); return -1; }
        if (b & kEnded) { atomic_store(&s->read_end, 1u, MO_RELAXED); return -1; }
        return 0;
    }
    if (!cap) return 0;
    u32 n = avail < cap ? avail : cap;
    // In the buffer for as long as the copy: odd, so a buffer the backend swaps out meanwhile
    // waits for this read to leave it (in_grow).
    atomic_add_fetch(&s->read_gen, 1u, MO_SEQ_CST);
    ring_get(atomic_load(&s->in.buf, MO_SEQ_CST), head, (u8*)buf, n);
    atomic_store(&s->in.head, head + n, MO_SEQ_CST);
    atomic_add_fetch(&s->read_gen, 1u, MO_RELEASE);
    if (atomic_load(&s->want, MO_SEQ_CST) & kWantRoom) {
        bits_and(&s->want, ~kWantRoom, MO_SEQ_CST);
        poke(s);
    }
    return (i32)n;
}

u32 io_stream_hold_peek(IoStream* s, const u8** data) {
    *data = nullptr;
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedFrom) return 0;
    if (atomic_load(&s->backend, MO_ACQUIRE) & kFailed) return 0;
    u64 tail = atomic_load(&s->in.tail, MO_ACQUIRE); // the tail first, then the buffer it was written in
    u64 head = s->in.head;
    u32 avail = (u32)(tail - head);
    if (!avail) return 0;
    const IoBuf* b = atomic_load(&s->in.buf, MO_SEQ_CST);
    u32 i = (u32)(head % b->cap);
    *data = b->data + i;
    return b->cap - i < avail ? b->cap - i : avail;
}

void io_stream_hold_take(IoStream* s, u32 n) {
    if (!n) return;
    atomic_store(&s->in.head, s->in.head + n, MO_SEQ_CST);
    if (atomic_load(&s->want, MO_SEQ_CST) & kWantRoom) {
        bits_and(&s->want, ~kWantRoom, MO_SEQ_CST);
        poke(s);
    }
}

bool io_stream_hold_write(IoStream* s, const void* data, u32 size) {
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedTo) return false; // the splice writes it
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    u32 h = atomic_load(&s->holder, MO_RELAXED);
    if ((b & (kFailed | kFailLate)) || (h & kIoStreamShut)) return false;
    if (!size) return true;
    u64 head = atomic_load(&s->out.head, MO_ACQUIRE);
    u64 tail = s->out.tail;
    u32 used = (u32)(tail - head);
    if (size > atomic_load(&s->out.cap, MO_RELAXED) - used && !out_adopt(s, head, used + size)) {
        atomic_store(&s->refused, atomic_load(&s->refused, MO_RELAXED) + 1, MO_RELAXED);
        if (used + size <= s->out.limit) { atomic_store(&s->grow_asked, used + size, MO_RELEASE); poke(s); } // offer enough next time
        return false;
    }
    ring_put(atomic_load(&s->out.buf, MO_RELAXED), tail, (const u8*)data, size);
    atomic_store(&s->out.tail, tail + size, MO_SEQ_CST);
    if (used + size > atomic_load(&s->out.high, MO_RELAXED)) atomic_store(&s->out.high, used + size, MO_RELAXED);
    if (atomic_load(&s->want, MO_SEQ_CST) & kWantOut) {
        bits_and(&s->want, ~kWantOut, MO_SEQ_CST);
        poke(s);
    }
    return true;
}

u32 io_stream_hold_room(IoStream* s) {
    if ((atomic_load(&s->backend, MO_ACQUIRE) & (kFailed | kFailLate)) || (atomic_load(&s->holder, MO_RELAXED) & kIoStreamShut)) return 0;
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedTo) return 0;
    // What fits now, in the buffer it has or the one on offer: a write of it is never
    // refused. Short of the limit, it asks the backend to offer the whole limit, once (a
    // caller that waits for room it has not grown to would otherwise never write, and so
    // never ask), and the next call says more.
    u32 used = (u32)(atomic_load(&s->out.tail, MO_RELAXED) - atomic_load(&s->out.head, MO_ACQUIRE));
    u32 cap = atomic_load(&s->out.cap, MO_RELAXED);
    // The offer's cap from beside it, never from the buffer, which the backend may free now
    // (io_stream_tend takes back an offer too small). A cap a moment stale is no worse than
    // the offer gone a moment after this returns.
    bool offered = !atomic_load(&s->out_old, MO_ACQUIRE) && atomic_load(&s->out_offer, MO_ACQUIRE);
    u32 offer_cap = offered ? atomic_load(&s->out_offer_cap, MO_ACQUIRE) : 0;
    u32 can = offer_cap > cap ? offer_cap : cap;
    if (can < s->out.limit && offer_cap < s->out.limit && !atomic_load(&s->grow_asked, MO_ACQUIRE)) {
        atomic_store(&s->grow_asked, s->out.limit, MO_RELEASE);
        poke(s);
    }
    return can - used;
}

u32 io_stream_hold_unsent(const IoStream* s) {
    return (u32)(atomic_load(&s->out.tail, MO_ACQUIRE) - atomic_load(&s->out.head, MO_ACQUIRE));
}

void io_stream_hold_shut(IoStream* s) {
    if (atomic_load(&s->holder, MO_RELAXED) & kIoStreamShut) return;
    bits_or(&s->holder, kIoStreamShut, MO_SEQ_CST);
    poke(s);
}

void io_stream_hold(IoStream* s) { atomic_add_fetch(&s->refs, 1u, MO_ACQ_REL); }

void io_stream_hold_close(IoStream* s) {
    bits_or(&s->holder, kIoStreamClosed, MO_SEQ_CST);
    poke(s);
    stream_unref(s);
}

void io_stream_unhold(IoStream* s) { stream_unref(s); }

i32 io_stream_hold_error(const IoStream* s) {
    return (atomic_load(&s->backend, MO_ACQUIRE) & (kFailed | kFailLate)) ? atomic_load(&s->error, MO_RELAXED) : 0;
}

// A lent way is the borrower's: the handle's read says 0, its write false (io.h).
bool lent_way(const IoStream* s, u32 way) { return (atomic_load(&s->lent, MO_ACQUIRE) & way) != 0; }

i32 IoQueue::read(Handle stream, void* buf, u32 cap) {
    IoStream* s = stream_at(*this, stream);
    if (s && lent_way(s, kIoLendRead)) return 0;
    return s ? io_stream_hold_read(s, buf, cap) : -1;
}

bool IoQueue::write(Handle stream, const void* data, u32 size) {
    IoStream* s = stream_at(*this, stream);
    return s && !lent_way(s, kIoLendWrite) && io_stream_hold_write(s, data, size);
}

u32 IoQueue::room(Handle stream) const {
    IoStream* s = stream_at(*this, stream);
    return s && !lent_way(s, kIoLendWrite) ? io_stream_hold_room(s) : 0;
}

u32 IoQueue::unsent(Handle stream) const {
    IoStream* s = stream_at(*this, stream);
    return s ? io_stream_hold_unsent(s) : 0;
}

void IoQueue::shut_write(Handle stream) {
    IoStream* s = stream_at(*this, stream);
    if (s && !lent_way(s, kIoLendWrite)) io_stream_hold_shut(s); // a lent write's end is the borrower's
}

void IoQueue::close(Handle stream) {
    if (!streams) return;
    IoStreamSlot* slot = streams->get(stream);
    if (!slot) return;
    IoStream* s = slot->s;
    streams->destroy(stream);
    bool lent = atomic_load(&s->lent, MO_ACQUIRE) & kLentOut;
    if (lent) io_stream_hold(s); // the borrower's wake, after the close: the lend's reference keeps it, this one the call
    io_stream_hold_close(s);
    if (lent) { wake_borrower(s); stream_unref(s); }
}

IoStream* io_stream_lend(IoQueue& q, Handle stream, u32 ways, void (*wake)(void*), void* wake_user) {
    IoStream* s = stream_at(q, stream);
    ways &= kIoLendRead | kIoLendWrite;
    if (!s || !ways) return nullptr;
    if ((ways & kIoLendRead) && (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedFrom)) return nullptr;
    if ((ways & kIoLendWrite) && (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedTo)) return nullptr;
    u32 none = 0;
    if (!atomic_compare_exchange(&s->lent, &none, ways | kLentOut, false, MO_SEQ_CST, MO_RELAXED)) return nullptr;
    atomic_add_fetch(&s->refs, 1u, MO_ACQ_REL);
    atomic_store(&s->wake_user, wake_user, MO_RELEASE);
    atomic_store(&s->wake, wake, MO_SEQ_CST);
    return s;
}

void io_stream_lend_end(IoStream* s) {
    if (!s) return;
    atomic_store(&s->wake, (void (*)(void*))nullptr, MO_SEQ_CST);
    atomic_store(&s->lent, 0u, MO_SEQ_CST);
    stream_unref(s);
}

Handle IoQueue::splice(const IoSpliceRequest& req) {
    IoStream* from = stream_at(*this, req.from);
    IoStream* to = stream_at(*this, req.to);
    if (!from || !to) { KV_ERROR("io", "splice: %s is not a live stream", from ? "`to`" : "`from`"); return Handle{}; }
    if (from->ops != to->ops || !from->ops || !from->ops->splice || from->ops_user != to->ops_user) {
        KV_ERROR("io", "splice: the two streams are not one backend's, or it does not splice");
        return Handle{};
    }
    if ((atomic_load(&from->spliced, MO_ACQUIRE) & kSplicedFrom) || (atomic_load(&to->spliced, MO_ACQUIRE) & kSplicedTo)) {
        KV_ERROR("io", "splice: a stream in a splice already");
        return Handle{};
    }
    if (atomic_load(&from->lent, MO_ACQUIRE) || atomic_load(&to->lent, MO_ACQUIRE)) {
        KV_ERROR("io", "splice: a stream lent (an HTTP request's body or sink)");
        return Handle{};
    }
    bits_or(&from->spliced, kSplicedFrom, MO_SEQ_CST);
    bits_or(&to->spliced, kSplicedTo, MO_SEQ_CST);
    Handle h = from->ops->splice(from->ops_user, *this, req, from, to);
    if (h.is_null()) { bits_and(&from->spliced, ~kSplicedFrom, MO_SEQ_CST); bits_and(&to->spliced, ~kSplicedTo, MO_SEQ_CST); }
    return h;
}

u32 io_stream_splice_move(IoStream* from, IoStream* to) {
    // `from`'s reader and `to`'s writer are this thread's while the splice runs.
    // Both rings are this thread's alone now (the holder is refused both), so `to`'s grows
    // here, in place, with no offer and no wait.
    u64 in_head = atomic_load(&from->in.head, MO_RELAXED);
    u32 avail = (u32)(atomic_load(&from->in.tail, MO_ACQUIRE) - in_head);
    u64 out_tail = atomic_load(&to->out.tail, MO_RELAXED);
    u64 out_head = atomic_load(&to->out.head, MO_ACQUIRE);
    u32 used = (u32)(out_tail - out_head);
    if (avail > to->out.cap - used && to->out.cap < to->out.limit) {
        u32 grown = to->out.cap;
        while (grown - used < avail && grown < to->out.limit) grown = grown * 2 > to->out.limit ? to->out.limit : grown * 2;
        if (IoBuf* b = buf_grown(to->out.buf, out_head, out_tail, grown)) {
            if (IoBuf* old = atomic_exchange(&to->out_old, (IoBuf*)nullptr, MO_ACQ_REL)) buf_free(old);
            buf_free(to->out.buf);
            atomic_store(&to->out.buf, b, MO_RELEASE);
            atomic_store(&to->out.cap, grown, MO_RELEASE);
        }
    }
    u32 room = to->out.cap - used;
    u32 n = avail < room ? avail : room;
    u32 moved = 0;
    u8 buf[4096];
    IoBuf* src = atomic_load(&from->in.buf, MO_ACQUIRE);
    while (moved < n) {
        u32 k = n - moved < sizeof buf ? n - moved : (u32)sizeof buf;
        ring_get(src, in_head + moved, buf, k);
        ring_put(to->out.buf, out_tail + moved, buf, k);
        moved += k;
    }
    if (moved) {
        atomic_store(&from->in.head, in_head + moved, MO_SEQ_CST);
        atomic_store(&to->out.tail, out_tail + moved, MO_SEQ_CST);
    }
    bits_and(&from->want, ~kWantRoom, MO_SEQ_CST); // the holder's read that would have poked never comes
    return moved;
}

u32 io_stream_in_queued(const IoStream* s) {
    return (u32)(atomic_load(&s->in.tail, MO_ACQUIRE) - atomic_load(&s->in.head, MO_ACQUIRE));
}

void io_stream_splice_end(IoStream* from, IoStream* to) {
    bits_and(&from->spliced, ~kSplicedFrom, MO_SEQ_CST);
    bits_and(&to->spliced, ~kSplicedTo, MO_SEQ_CST);
}

void io_stream_backend_shut(IoStream* s) { bits_or(&s->holder, kIoStreamShut, MO_SEQ_CST); }

bool IoQueue::stream_info(Handle stream, IoStreamInfo* out) const {
    *out = IoStreamInfo{};
    IoStream* s = stream_at(*this, stream);
    if (!s) return false;
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    u32 h = atomic_load(&s->holder, MO_RELAXED);
    out->ended = atomic_load(&s->read_end, MO_RELAXED) != 0;
    out->shut = (h & kIoStreamShut) != 0;
    out->closed = over(s, b, h);
    out->open = !out->closed;
    out->error = (b & (kFailed | kFailLate)) ? atomic_load(&s->error, MO_RELAXED) : 0;
    out->bytes_in = atomic_load(&s->in.head, MO_ACQUIRE);
    out->bytes_out = atomic_load(&s->out.head, MO_ACQUIRE);
    out->in_limit = s->in.limit;
    out->out_limit = s->out.limit;
    out->in_cap = atomic_load(&s->in.cap, MO_ACQUIRE);
    out->out_cap = atomic_load(&s->out.cap, MO_ACQUIRE);
    out->in_queued = (u32)(atomic_load(&s->in.tail, MO_ACQUIRE) - out->bytes_in);
    out->out_queued = (u32)(atomic_load(&s->out.tail, MO_ACQUIRE) - out->bytes_out);
    out->in_high = atomic_load(&s->in.high, MO_RELAXED);
    out->out_high = atomic_load(&s->out.high, MO_RELAXED);
    out->refused = atomic_load(&s->refused, MO_RELAXED);
    return true;
}

} // namespace kv
