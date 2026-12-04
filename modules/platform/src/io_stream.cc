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
struct IoByteRing {
    u8* data;
    u32 cap;
    u32 high;     // the most it has held: written by its writer, read by anyone (atomic)
    u64 head;     // read so far: its reader's (atomic)
    u64 tail;     // written so far: its writer's (atomic)
};


namespace {

// Backend's flags.
constexpr u32 kEnded  = 1;
constexpr u32 kFailed = 2;
constexpr u32 kGoneB  = 4; // released by the backend
// A splice's (`spliced`).
constexpr u32 kSplicedFrom = 1;
constexpr u32 kSplicedTo   = 2;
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


// Copies `n` bytes into the ring at position `at`, wrapping.
void ring_put(IoByteRing& r, u64 at, const u8* src, u32 n) {
    u32 i = (u32)(at % r.cap);
    u32 first = r.cap - i < n ? r.cap - i : n;
    memcpy(r.data + i, src, first);
    if (n > first) memcpy(r.data, src + first, n - first);
}

void ring_get(const IoByteRing& r, u64 at, u8* dst, u32 n) {
    u32 i = (u32)(at % r.cap);
    u32 first = r.cap - i < n ? r.cap - i : n;
    memcpy(dst, r.data + i, first);
    if (n > first) memcpy(dst + first, r.data, n - first);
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
    i32    error;    // set before kFailed (atomic)
    u32    refs;     // the backend's and the holder's (atomic)
    // The holder's alone.
    u32    spliced;  // kSplicedFrom, kSplicedTo (atomic): the holder's read or write is the backend's
    u64    refused;
    bool   read_end;
    bool   read_failed; // read has said -1 for the failure
};

struct IoStreamSlot {
    IoStream*   s;
    const void* owner;
};

namespace {

void stream_unref(IoStream* s) {
    if (atomic_sub_fetch(&s->refs, 1u, MO_ACQ_REL) == 0) mem_free(s);
}

// The holder tells the backend, unless the backend is gone.
void poke(IoStream* s) {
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
    return (backend & kFailed) || (s->read_end && (holder & kIoStreamShut));
}

} // namespace

IoStream* io_stream_make(u32 in_limit, u32 out_limit, const IoStreamOps* ops, void* ops_user, void* user) {
    if (!in_limit || !out_limit) return nullptr;
    usize bytes = sizeof(IoStream) + (usize)in_limit + (usize)out_limit;
    IoStream* s = (IoStream*)mem_alloc(bytes);
    if (!s) return nullptr;
    memset((void*)s, 0, sizeof(IoStream));
    s->ops = ops;
    s->ops_user = ops_user;
    s->user = user;
    s->in.data = (u8*)(s + 1);
    s->in.cap = in_limit;
    s->out.data = s->in.data + in_limit;
    s->out.cap = out_limit;
    s->refs = 1;
    return s;
}

void* io_stream_user(const IoStream* s) { return s->user; }

bool io_stream_is(const IoStream* s, const IoStreamOps* ops) { return s && s->ops == ops; }

u32 io_stream_in_room(const IoStream* s) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    return s->in.cap - (u32)(s->in.tail - head);
}

u32 io_stream_fill(IoStream* s, const void* data, u32 size, bool* was_empty) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    u32 used = (u32)(s->in.tail - head);
    u32 room = s->in.cap - used;
    u32 n = size < room ? size : room;
    if (was_empty) *was_empty = used == 0 && n > 0;
    if (!n) return 0;
    ring_put(s->in, s->in.tail, (const u8*)data, n);
    atomic_store(&s->in.tail, s->in.tail + n, MO_RELEASE);
    if (used + n > atomic_load(&s->in.high, MO_RELAXED)) atomic_store(&s->in.high, used + n, MO_RELAXED);
    return n;
}

u32 io_stream_in_span(IoStream* s, u8** data) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    u32 room = s->in.cap - (u32)(s->in.tail - head);
    u32 i = (u32)(s->in.tail % s->in.cap);
    u32 run = s->in.cap - i < room ? s->in.cap - i : room;
    *data = s->in.data + i;
    return run;
}

void io_stream_in_commit(IoStream* s, u32 n, bool* was_empty) {
    u64 head = atomic_load(&s->in.head, MO_ACQUIRE);
    u32 used = (u32)(s->in.tail - head);
    if (was_empty) *was_empty = used == 0 && n > 0;
    if (!n) return;
    atomic_store(&s->in.tail, s->in.tail + n, MO_RELEASE);
    if (used + n > atomic_load(&s->in.high, MO_RELAXED)) atomic_store(&s->in.high, used + n, MO_RELAXED);
}

bool io_stream_in_full(IoStream* s) {
    bits_or(&s->want, kWantRoom, MO_SEQ_CST);
    if (io_stream_in_room(s) == 0) return true;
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
    u32 queued = io_stream_out_queued(s);
    u32 i = (u32)(s->out.head % s->out.cap);
    u32 run = s->out.cap - i < queued ? s->out.cap - i : queued;
    *data = s->out.data + i;
    return run;
}

void io_stream_out_consume(IoStream* s, u32 n) {
    atomic_store(&s->out.head, s->out.head + n, MO_RELEASE);
}

void io_stream_end(IoStream* s) { bits_or(&s->backend, kEnded, MO_RELEASE); }

void io_stream_fail(IoStream* s, i32 err) {
    if (atomic_load(&s->backend, MO_ACQUIRE) & kFailed) return;
    atomic_store(&s->error, err ? err : (i32)Err::Io, MO_RELAXED);
    bits_or(&s->backend, kFailed, MO_RELEASE);
}

u32 io_stream_holder(const IoStream* s) { return atomic_load(&s->holder, MO_ACQUIRE); }

void io_stream_release(IoStream* s) {
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    if (!(b & (kFailed | kEnded))) io_stream_fail(s, Err::Cancelled);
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
    if ((b & kFailed) && !s->read_failed) return true;
    if (atomic_load(&s->in.tail, MO_ACQUIRE) != atomic_load(&s->in.head, MO_RELAXED)) return true;
    return (b & kEnded) && !s->read_end;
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

i32 IoQueue::read(Handle stream, void* buf, u32 cap) {
    IoStream* s = stream_at(*this, stream);
    if (!s) return -1;
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedFrom) return 0; // the splice reads it
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    if (b & kFailed) { s->read_failed = true; return -1; }
    u64 tail = atomic_load(&s->in.tail, MO_ACQUIRE);
    u64 head = s->in.head;
    u32 avail = (u32)(tail - head);
    if (avail == 0) {
        if (b & kEnded) { s->read_end = true; return -1; }
        return 0;
    }
    if (!cap) return 0;
    u32 n = avail < cap ? avail : cap;
    ring_get(s->in, head, (u8*)buf, n);
    atomic_store(&s->in.head, head + n, MO_SEQ_CST);
    if (atomic_load(&s->want, MO_SEQ_CST) & kWantRoom) {
        bits_and(&s->want, ~kWantRoom, MO_SEQ_CST);
        poke(s);
    }
    return (i32)n;
}

bool IoQueue::write(Handle stream, const void* data, u32 size) {
    IoStream* s = stream_at(*this, stream);
    if (!s) return false;
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedTo) return false; // the splice writes it
    u32 b = atomic_load(&s->backend, MO_ACQUIRE);
    u32 h = atomic_load(&s->holder, MO_RELAXED);
    if ((b & kFailed) || (h & kIoStreamShut)) return false;
    if (!size) return true;
    u64 head = atomic_load(&s->out.head, MO_ACQUIRE);
    u64 tail = s->out.tail;
    u32 used = (u32)(tail - head);
    if (size > s->out.cap - used) { ++s->refused; return false; }
    ring_put(s->out, tail, (const u8*)data, size);
    atomic_store(&s->out.tail, tail + size, MO_SEQ_CST);
    if (used + size > s->out.high) s->out.high = used + size;
    if (atomic_load(&s->want, MO_SEQ_CST) & kWantOut) {
        bits_and(&s->want, ~kWantOut, MO_SEQ_CST);
        poke(s);
    }
    return true;
}

u32 IoQueue::room(Handle stream) const {
    IoStream* s = stream_at(*this, stream);
    if (!s) return 0;
    if ((atomic_load(&s->backend, MO_ACQUIRE) & kFailed) || (atomic_load(&s->holder, MO_RELAXED) & kIoStreamShut)) return 0;
    if (atomic_load(&s->spliced, MO_ACQUIRE) & kSplicedTo) return 0;
    return s->out.cap - (u32)(atomic_load(&s->out.tail, MO_RELAXED) - atomic_load(&s->out.head, MO_ACQUIRE));
}

u32 IoQueue::unsent(Handle stream) const {
    IoStream* s = stream_at(*this, stream);
    return s ? (u32)(atomic_load(&s->out.tail, MO_ACQUIRE) - atomic_load(&s->out.head, MO_ACQUIRE)) : 0;
}

void IoQueue::shut_write(Handle stream) {
    IoStream* s = stream_at(*this, stream);
    if (!s || (atomic_load(&s->holder, MO_RELAXED) & kIoStreamShut)) return;
    bits_or(&s->holder, kIoStreamShut, MO_SEQ_CST);
    poke(s);
}

void IoQueue::close(Handle stream) {
    if (!streams) return;
    IoStreamSlot* slot = streams->get(stream);
    if (!slot) return;
    IoStream* s = slot->s;
    streams->destroy(stream);
    bits_or(&s->holder, kIoStreamClosed, MO_SEQ_CST);
    poke(s);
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
    bits_or(&from->spliced, kSplicedFrom, MO_SEQ_CST);
    bits_or(&to->spliced, kSplicedTo, MO_SEQ_CST);
    Handle h = from->ops->splice(from->ops_user, *this, req, from, to);
    if (h.is_null()) { bits_and(&from->spliced, ~kSplicedFrom, MO_SEQ_CST); bits_and(&to->spliced, ~kSplicedTo, MO_SEQ_CST); }
    return h;
}

u32 io_stream_splice_move(IoStream* from, IoStream* to) {
    // `from`'s reader and `to`'s writer are this thread's while the splice runs.
    u64 in_head = atomic_load(&from->in.head, MO_RELAXED);
    u32 avail = (u32)(atomic_load(&from->in.tail, MO_ACQUIRE) - in_head);
    u64 out_tail = atomic_load(&to->out.tail, MO_RELAXED);
    u32 room = to->out.cap - (u32)(out_tail - atomic_load(&to->out.head, MO_ACQUIRE));
    u32 n = avail < room ? avail : room;
    u32 moved = 0;
    u8 buf[4096];
    while (moved < n) {
        u32 k = n - moved < sizeof buf ? n - moved : (u32)sizeof buf;
        ring_get(from->in, in_head + moved, buf, k);
        ring_put(to->out, out_tail + moved, buf, k);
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
    out->ended = s->read_end;
    out->shut = (h & kIoStreamShut) != 0;
    out->closed = over(s, b, h);
    out->open = !out->closed;
    out->error = (b & kFailed) ? atomic_load(&s->error, MO_RELAXED) : 0;
    out->bytes_in = atomic_load(&s->in.head, MO_ACQUIRE);
    out->bytes_out = atomic_load(&s->out.head, MO_ACQUIRE);
    out->in_limit = s->in.cap;
    out->out_limit = s->out.cap;
    out->in_queued = (u32)(atomic_load(&s->in.tail, MO_ACQUIRE) - out->bytes_in);
    out->out_queued = (u32)(atomic_load(&s->out.tail, MO_ACQUIRE) - out->bytes_out);
    out->in_high = atomic_load(&s->in.high, MO_RELAXED);
    out->out_high = s->out.high;
    out->refused = s->refused;
    return true;
}

} // namespace kv
