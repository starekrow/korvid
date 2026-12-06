#include "korvid/platform/io.h"
#include "korvid/core/os_error.h"
#include "korvid/core/format.h"
#include "korvid/core/sha256.h"
#include "korvid/core/sort.h"
#include "korvid/core/log.h"
#include "korvid/core/time.h"
#include "korvid/core/utf8.h"
#include "korvid/inflate/inflate.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#include "io_ring.h"
#include "io_internal.h"
#include "blocking.h"
#include "io_task.h"
#include "korvid/platform/io_provider.h"
#include "os_file.h"
#include "os_paths.h"
#include "korvid/platform/module.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <time.h> // clock_gettime: find_folded's racy listings
#endif

namespace kv {

namespace {

// The tree's lock, made at its first use (a function's static is made once, safely), and the
// queue attached. Every change to an attached queue's mounts, and every lookup in them, holds it.
OsMutex& tree_mutex() {
    static struct Lock { OsMutex m; Lock() { os_mutex_init(&m); } } lock;
    return lock.m;
}
IoQueue* g_tree = nullptr; // atomic: read by any thread, written by the attaching one

// Holds the tree's lock for a scope when `q` is the attached queue; nothing otherwise.
struct TreeGuard {
    bool held = false;
    explicit TreeGuard(const IoQueue* q) { if (q && atomic_load(&g_tree, MO_ACQUIRE) == q) { os_mutex_lock(&tree_mutex()); held = true; } }
    ~TreeGuard() { if (held) os_mutex_unlock(&tree_mutex()); }
};

constexpr f64 kWatchEvery = 0.25; // seconds between looks at a watched archive's file (IoMountWatch)

// Whether a read queued or in flight borrows `fd` (a pack's file).
bool fd_borrowed(const IoQueue& q, Handle fd) {
    for (u32 i = 0; i < q.entries->len; ++i) {
        if (!q.entries->is_alive(i)) continue;
        const IoEntry& e = q.entries->items[i];
        if (e.fd_borrowed && e.status == IoStatus::Pending && e.fd == fd) return true;
    }
    return false;
}

// Unmounted packs' files, closed once nothing borrows them (all of them, at the queue's end).
void close_retired(IoQueue& q, bool all) {
    for (u32 i = q.retired_fds.len; i-- > 0;) {
        if (!all && fd_borrowed(q, q.retired_fds[i])) continue;
        os_file_close(q.retired_fds[i]);
        q.retired_fds[i] = q.retired_fds.last();
        q.retired_fds.pop();
    }
    if (all) q.retired_fds.free();
}

} // namespace

namespace {

constexpr u32 kRingEntries = 256;

void* io_resolve(kv_handle h, void* ctx) { return ((IoQueue*)ctx)->entries->get(Handle{h}); }

int io_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    IoQueue& q = *(IoQueue*)ctx;
    IoEntry* e = q.entries->get(Handle{h});
    if (!e) return format(out, cap, "stale");
    const char* st = e->status == IoStatus::Pending ? (e->in_flight ? "in flight" : "pending") :
                     e->status == IoStatus::Done ? "done" : e->status == IoStatus::Failed ? "failed" : "cancelled";
    return format(out, cap, "%s '%s'", st, e->path.c_str());
}

// Higher priority first, then submission order.
int compare_queued(const void* a, const void* b, void* ctx) {
    IoQueue& q = *(IoQueue*)ctx;
    const IoEntry* x = q.entries->get(*(const Handle*)a);
    const IoEntry* y = q.entries->get(*(const Handle*)b);
    if (!x || !y) return 0;
    if (x->priority != y->priority) return (u8)x->priority > (u8)y->priority ? -1 : 1;
    return x->sequence < y->sequence ? -1 : (x->sequence > y->sequence ? 1 : 0);
}

Allocator* entry_alloc(const IoEntry& e) { return e.alloc ? e.alloc : mem_general(); }

// The path the OS is given.
const char* entry_file(const IoEntry& e) { return e.path.c_str(); }

bool entry_set_path(IoEntry& e, const char* path) {
    e.path.set(path, entry_alloc(e));
    return true;
}

void entry_free_path(IoEntry& e) { e.path.free(); }

IoOwned* owned_of(const IoQueue& q, const void* owner) {
    if (!owner || !q.owned) return nullptr;
    for (IoOwned& o : *q.owned) if (o.owner == owner) return &o;
    return nullptr;
}

} // namespace

void io_owner_took(IoQueue& q, const void* owner) {
    if (!owner) return;
    IoOwned* o = owned_of(q, owner);
    if (!o) {
        IoOwned fresh;
        fresh.owner = owner;
        fresh.done.alloc = q.completed.alloc;
        q.owned->push(fresh);
        o = &(*q.owned)[q.owned->len - 1];
    }
    ++o->out;
}

bool io_files_full(const IoQueue& q) { return q.entries->live - q.provider_live >= q.max_files; }

void io_complete(IoQueue& q, IoCompletion c) {
    IoEntry* e = q.entries->get(c.request);
    c.owner = e ? e->owner : nullptr;
    IoOwned* o = owned_of(q, c.owner);
    if (o && o->out) --o->out;
    if (e && e->dropped) { // a drain's: nobody is waiting for it
        if (c.bytes.data) c.bytes.free();
        if (io_is_stream(q, c.made)) q.close(c.made);
        io_providers_entry_gone(q, c.request, *e);
        entry_free_path(*e);
        q.entries->destroy(c.request);
        return;
    }
    (o ? o->done : q.completed).push(c);
    ++q.unreaped;
}

namespace {

// A stat on the ring: the kernel's answer, then a copy of the path, which must not move
// while the request is in flight (the pool's entries do, when it grows).
usize stat_block_size(const IoEntry& e) { return io_ring_stat_size() + strlen(entry_file(e)) + 1; }
void drop_stat_block(IoEntry& e) {
    if (e.stat && e.buf) { free_in(mem_general(), e.buf, stat_block_size(e)); e.buf = nullptr; }
}

void complete_failed(IoQueue& q, Handle h, IoEntry& e, IoCompletion& out, i32 err) {
    out.request = h; out.user = e.user; out.status = IoStatus::Failed; out.error = err;
    e.status = IoStatus::Failed;
    if (e.stat) ++q.stats_failed; else if (e.write) ++q.writes_failed; else ++q.reads_failed;
}

// A stat's answer onto its completion: 0 is Done (nothing there included), else Failed.
void complete_stat(IoQueue& q, Handle h, IoEntry& e, IoCompletion& out, i32 err, const IoStat& st) {
    if (err) { complete_failed(q, h, e, out, err); return; }
    out.request = h; out.user = e.user; out.status = IoStatus::Done; out.stat = st;
    e.status = IoStatus::Done;
    ++q.stats_done;
}

} // namespace

bool io_entry_over_caps(const IoMount& m, PackEntry& e, const char* name) {
    const IoMountCaps& c = m.caps;
    bool over_size  = e.size > c.entry_bytes;
    bool over_ratio = e.method == ZipDeflate && c.ratio && e.size > (e.csize ? e.csize : 1) * (u64)c.ratio;
    if (!over_size && !over_ratio) return false;
    if (!(e.flags & PackEntryOverCap)) {
        e.flags |= PackEntryOverCap;
        if (over_size)
            KV_WARN("io", "'%s': %llu bytes inflated, past its mount's cap of %llu: refused", name, (unsigned long long)e.size,
                    (unsigned long long)c.entry_bytes);
        else
            KV_WARN("io", "'%s': %llu bytes from %llu stored, past its mount's ratio of %u to 1: refused", name,
                    (unsigned long long)e.size, (unsigned long long)e.csize, c.ratio);
    }
    return true;
}

namespace {

// What a finished read delivers, as io_read_file would: the bytes in an IoBytes, a NUL after
// them, the allocator they came from with them. Every read buffer is its size and one
// more for that NUL. A deflated pack entry is inflated into a buffer of its own size, and
// the CRC-32 checked where the entry asks. A failure frees the data and turns the
// completion Failed.
void deliver(IoQueue& q, IoEntry& e, IoCompletion& c) {
    if (c.status != IoStatus::Done || e.write) return;
    Allocator* a = entry_alloc(e);
    IoBytes& b = c.bytes;
    b.alloc = a;
    auto fail = [&](i32 err) {
        free_in(a, b.data, b.size + 1);
        b = IoBytes{};
        c.status = IoStatus::Failed; c.error = err;
        e.status = IoStatus::Failed; --q.reads_done; ++q.reads_failed;
    };
    if (e.ranged && !e.clip && b.size != e.length) { // the file ended inside the pack entry
        KV_WARN("io", "'%s': %llu of %llu bytes", e.path.c_str(), (unsigned long long)b.size, (unsigned long long)e.length);
        fail(EIO);
        return;
    }
    if (e.ranged && e.method == ZipDeflate) {
        u8* out = (u8*)alloc_in(a, e.unpacked + 1);
        InflateOut r = out ? inflate_raw(b.data, b.size, out, e.unpacked) : InflateOut{};
        if (!out || r.result != InflateResult::Ok || r.produced != e.unpacked) {
            KV_WARN("io", "'%s': %s", e.path.c_str(), out ? inflate_result_name(r.result) : "out of memory");
            free_in(a, out, e.unpacked + 1);
            fail(EILSEQ);
            return;
        }
        free_in(a, b.data, b.size + 1);
        b.data = out; b.size = e.unpacked;
        ++q.inflated;
    }
    if (e.check && crc32(0, b.data, b.size) != e.crc) {
        KV_WARN("io", "'%s': CRC-32 mismatch", e.path.c_str());
        fail(EILSEQ);
        ++q.crc_failures;
        return;
    }
    if (e.cut) { // a range of a deflated entry, cut from it now it is whole and checked
        u64 off = e.cut_offset < b.size ? e.cut_offset : b.size;
        usize len = (usize)(b.size - off);
        if (e.cut_length && e.cut_length < len) len = e.cut_length;
        u8* part = (u8*)alloc_in(a, len + 1);
        if (!part) { fail(ENOMEM); return; }
        memcpy(part, b.data + off, len);
        free_in(a, b.data, b.size + 1);
        b.data = part;
        b.size = len;
    }
    b.data[b.size] = 0;
}

// A write's copy goes once the write is over, whatever happened to it.
void drop_write_copy(IoEntry& e) {
    if (e.write && e.buf) { free_in(entry_alloc(e), e.buf, e.size ? e.size : 1); e.buf = nullptr; }
}

// A read_file range against the file as it is now: `length` cut to what is there from
// `offset` (0 bytes for an offset past the end), and 0 meaning to the end.
bool clip_range(IoEntry& e, Handle fd, i32* err) {
    u64 size = 0;
    if (!os_file_size(fd, &size, err)) return false;
    u64 left = e.offset < size ? size - e.offset : 0;
    if (!e.length || e.length > left) e.length = (usize)left;
    e.size = e.length;
    return true;
}

// ---- the synchronous backend: one read, write or stat, now -----------------------------------
void perform_sync(IoQueue& q, Handle h, IoCompletion& out) {
    IoEntry* e = q.entries->get(h);
    out.request = h;
    out.user    = e->user;
    if (e->status == IoStatus::Cancelled) { out.status = IoStatus::Cancelled; drop_write_copy(*e); return; }

    if (e->stat) {
        IoStat st;
        i32 err = io_stat_errno(entry_file(*e), &st);
        complete_stat(q, h, *e, out, err, st);
        return;
    }

    if (e->write) {
        if (e->fail_errno) { complete_failed(q, h, *e, out, e->fail_errno); drop_write_copy(*e); return; } // under the tree: EROFS
        i32 err = 0;
        Handle f = os_file_open(entry_file(*e), true, &err);
        if (!os_handle_open(f)) { complete_failed(q, h, *e, out, err); drop_write_copy(*e); return; }
        usize put = 0;
        while (put < e->size) {
            i64 n = os_file_write(f, e->buf + put, e->size - put, &err);
            if (n <= 0) break;
            put += (usize)n;
        }
        os_file_close(f);
        if (put != e->size) { complete_failed(q, h, *e, out, err ? err : EIO); drop_write_copy(*e); return; }
        out.status  = IoStatus::Done;
        out.written = e->size;
        e->status   = IoStatus::Done;
        ++q.writes_done;
        drop_write_copy(*e);
        return;
    }

    if (e->fail_errno) { complete_failed(q, h, *e, out, e->fail_errno); return; }
    if (e->ranged) {
        i32 err = 0;
        Handle fd = e->fd_borrowed ? e->fd : os_file_open(entry_file(*e), false, &err);
        if (!os_handle_open(fd)) { complete_failed(q, h, *e, out, err); return; }
        if (e->clip && !clip_range(*e, fd, &err)) { os_file_close(fd); complete_failed(q, h, *e, out, err); return; }
        Allocator* a = entry_alloc(*e);
        usize room = e->length + 1; // as allocated: a file that shrank leaves length less
        u8* data = (u8*)alloc_in(a, room);
        usize got = 0;
        while (data && got < e->length) {
            i64 n = os_file_read_at(fd, data + got, e->length - got, e->offset + got, &err);
            if (n <= 0) break;
            got += (usize)n;
        }
        if (!e->fd_borrowed) os_file_close(fd);
        if (data && e->clip && got < e->length && !err) e->length = got; // the file shrank since it was sized: what is there
        if (!data || got != e->length) { free_in(a, data, room); complete_failed(q, h, *e, out, data ? (err ? err : EIO) : ENOMEM); return; }
        out.status = IoStatus::Done; out.bytes.data = data; out.bytes.size = got;
        e->status = IoStatus::Done;
        ++q.reads_done;
        deliver(q, *e, out);
        return;
    }

    i32 err = 0;
    Handle f = os_file_open(entry_file(*e), false, &err);
    if (!os_handle_open(f)) { complete_failed(q, h, *e, out, err); return; }
    u64 size = 0;
    if (!os_file_size(f, &size, &err)) { os_file_close(f); complete_failed(q, h, *e, out, err); return; }
    usize len = (usize)size;

    Allocator* a = entry_alloc(*e);
    u8* data = (u8*)alloc_in(a, len + 1);
    usize got = 0;
    while (data && got < len) {
        i64 n = os_file_read_at(f, data + got, len - got, got, &err);
        if (n <= 0) break;
        got += (usize)n;
    }
    os_file_close(f);
    if (!data || got != len) {
        free_in(a, data, len + 1);
        complete_failed(q, h, *e, out, data ? EIO : ENOMEM);
        return;
    }
    out.status = IoStatus::Done;
    out.bytes.data = data;
    out.bytes.size = len;
    e->status  = IoStatus::Done;
    ++q.reads_done;
    deliver(q, *e, out);
}

// ---- the ring backend --------------------------------------------------------------------------

// Stage one: opens and sizes the file, so the budget can decide. False (with a completion
// pushed) when the file cannot be opened.
bool ring_open(IoQueue& q, Handle h, IoEntry& e) {
    if (e.fail_errno) { IoCompletion c{}; complete_failed(q, h, e, c, e.fail_errno); io_complete(q, c); return false; }
    if (os_handle_open(e.fd)) return true; // opened for sizing earlier, or a pack's borrowed descriptor
    i32 err = 0;
    if (e.write) {
        Handle fd = os_file_open(entry_file(e), true, &err);
        if (!os_handle_open(fd)) { IoCompletion c{}; complete_failed(q, h, e, c, err); drop_write_copy(e); io_complete(q, c); return false; }
        e.fd = fd;
        e.done = 0;
        return true;
    }
    Handle fd = os_file_open(entry_file(e), false, &err);
    if (!os_handle_open(fd)) { IoCompletion c{}; complete_failed(q, h, e, c, err); io_complete(q, c); return false; }
    if (e.clip && !clip_range(e, fd, &err)) { os_file_close(fd); IoCompletion c{}; complete_failed(q, h, e, c, err); io_complete(q, c); return false; }
    if (e.ranged) { e.fd = fd; e.size = e.length; e.done = 0; return true; }
    u64 size = 0;
    if (!os_file_size(fd, &size, &err)) { os_file_close(fd); IoCompletion c{}; complete_failed(q, h, e, c, err); io_complete(q, c); return false; }
    e.fd   = fd;
    e.size = (usize)size;
    e.done = 0;
    return true;
}

// Stage two: the buffer and the first read, or the first write of the copy.
bool ring_start(IoQueue& q, Handle h, IoEntry& e) {
    if (!e.write) {
        e.buf = (u8*)alloc_in(entry_alloc(e), e.size + 1); // and one for the NUL
        if (!e.buf) { os_file_close(e.fd); e.fd = Handle{}; IoCompletion c{}; complete_failed(q, h, e, c, ENOMEM); io_complete(q, c); return false; }
    }
    e.in_flight = true;
    ++q.in_flight;
    q.bytes_in_flight += e.size;
    q.bytes_submitted += e.size;
    // An empty file: nothing to move; the ring still answers with 0 bytes, which is Done.
    u32 len = e.size > 0x7FFFFFFFu ? 0x7FFFFFFFu : (u32)e.size;
    if (e.write) io_ring_push_write(q.ring, e.fd, e.buf, len, 0, h.bits);
    else io_ring_push_read(q.ring, e.fd, e.buf, len, e.ranged ? e.offset : 0, h.bits);
    return true;
}

// A stat the ring answered: `res` 0 with the kernel's record, or a negative errno, of which
// "nothing there" is an answer and not a failure.
void ring_finish_stat(IoQueue& q, Handle h, IoEntry& e, i32 res) {
    IoCompletion c{};
    if (e.status == IoStatus::Cancelled) { c.request = h; c.user = e.user; c.status = IoStatus::Cancelled; }
    else {
        IoStat st;
        i32 err = res < 0 ? -res : 0;
        if (err == ENOENT || err == ENOTDIR) err = 0;
        else if (!err) io_ring_stat_read(e.buf, &st);
        complete_stat(q, h, e, c, err, st);
    }
    drop_stat_block(e);
    e.in_flight = false;
    --q.in_flight;
    io_complete(q, c);
}

void ring_finish(IoQueue& q, Handle h, IoEntry& e, IoStatus status, i32 err, usize size) {
    IoCompletion c{};
    c.request = h; c.user = e.user; c.status = status; c.error = err;
    if (e.write) {
        c.written = size;
        if (status == IoStatus::Done) ++q.writes_done; else if (status == IoStatus::Failed) ++q.writes_failed;
        drop_write_copy(e);
    }
    else if (status == IoStatus::Done) { c.bytes.data = e.buf; c.bytes.size = size; ++q.reads_done; e.status = status; deliver(q, e, c); status = e.status; }
    else { free_in(entry_alloc(e), e.buf, e.size + 1); if (status == IoStatus::Failed) ++q.reads_failed; }
    if (os_handle_open(e.fd) && !e.fd_borrowed) os_file_close(e.fd);
    q.bytes_in_flight -= e.size;
    e.fd = Handle{}; e.buf = nullptr; e.in_flight = false; e.status = status;
    --q.in_flight;
    io_complete(q, c);
}

// Takes every completion the ring has: whole reads finish, short reads continue.
void ring_reap(IoQueue& q) {
    u64 user; i32 res;
    while (io_ring_pop(q.ring, &user, &res)) {
        Handle h{user};
        IoEntry* e = q.entries->get(h);
        if (!e || !e->in_flight) { KV_WARN("io", "completion for an unknown request"); continue; }
        if (e->stat) { ring_finish_stat(q, h, *e, res); continue; }
        if (e->status == IoStatus::Cancelled) { ring_finish(q, h, *e, IoStatus::Cancelled, 0, 0); continue; }
        if (res < 0) { ring_finish(q, h, *e, IoStatus::Failed, -res, 0); continue; }
        e->done += (usize)res;
        if (e->write && res == 0 && e->done < e->size) { ring_finish(q, h, *e, IoStatus::Failed, ENOSPC, e->done); continue; }
        if (res == 0 || e->done >= e->size) { ring_finish(q, h, *e, IoStatus::Done, 0, e->done); continue; }
        // A short read or write: ask for the rest. A file that shrank answers 0 and ends it.
        usize left = e->size - e->done;
        u32 len = left > 0x7FFFFFFFu ? 0x7FFFFFFFu : (u32)left;
        if (e->write) io_ring_push_write(q.ring, e->fd, e->buf + e->done, len, e->done, h.bits);
        else io_ring_push_read(q.ring, e->fd, e->buf + e->done, len, (e->ranged ? e->offset : 0) + e->done, h.bits);
    }
}

// One pump's admissions: queued reads in priority order, cancelled ones completed, the
// rest handed over while `budget` (bytes; 0 unlimited) and the in-flight cap allow. Idle
// reads are taken only when `idle` says so. Returns the bytes admitted; sets *capped when
// an admissible read was left waiting on the budget.
usize admit(IoQueue& q, usize budget, bool idle, bool* capped) {
    if (q.queued.len > 1) kv::sort(q.queued.data, q.queued.len, sizeof(Handle), compare_queued, &q);
    usize submitted = 0;
    u32 taken = 0;
    *capped = false;
    for (; taken < q.queued.len; ++taken) {
        Handle h = q.queued[taken];
        IoEntry* e = q.entries->get(h);
        if (e->status == IoStatus::Cancelled) {
            IoCompletion c{};
            c.request = h; c.user = e->user; c.status = IoStatus::Cancelled;
            drop_write_copy(*e);
            io_complete(q, c);
            continue;
        }
        if (e->priority == IoPriority::Idle && !idle) break; // sorted last: nothing admissible follows
        if (e->stat && q.ring && (!io_ring_can_stat(q.ring) || q.stat_on_tasks || e->tree) && q.tasks) {
            if (!io_tasks_stat(q, h, *e)) { IoCompletion c{}; complete_failed(q, h, *e, c, ENOMEM); io_complete(q, c); }
            continue;
        }
        if (!q.ring || (e->stat && (!io_ring_can_stat(q.ring) || q.stat_on_tasks || e->tree))) {
            // The synchronous path learns the size by reading; it stops once the budget is passed.
            IoCompletion c{};
            perform_sync(q, h, c);
            io_complete(q, c);
            submitted += c.bytes.size + c.written;
            q.bytes_submitted += c.bytes.size + c.written;
            if (budget && submitted >= budget) { ++taken; break; }
            continue;
        }
        if (!io_ring_can_push(q.ring)) break;
        if (e->stat) {
            e->buf = (u8*)alloc_in(mem_general(), stat_block_size(*e));
            if (!e->buf) { IoCompletion c{}; complete_failed(q, h, *e, c, ENOMEM); io_complete(q, c); continue; }
            char* path = (char*)e->buf + io_ring_stat_size();
            memcpy(path, entry_file(*e), strlen(entry_file(*e)) + 1);
            e->in_flight = true;
            ++q.in_flight;
            io_ring_push_stat(q.ring, path, e->buf, h.bits);
            continue;
        }
        if (!ring_open(q, h, *e)) continue;
        if (budget && submitted && submitted + e->size > budget) { *capped = true; break; }
        if (q.budget.bytes_in_flight && q.in_flight && q.bytes_in_flight + e->size > q.budget.bytes_in_flight) { *capped = true; break; }
        if (ring_start(q, h, *e)) submitted += e->size;
    }
    if (taken) {
        for (u32 i = taken; i < q.queued.len; ++i) q.queued[i - taken] = q.queued[i];
        q.queued.len -= taken;
    }
    if (q.ring) {
        io_ring_enter(q.ring, 0);
        ring_reap(q);
        io_ring_enter(q.ring, 0); // continuations of short reads
    }
    return submitted;
}

} // namespace

i32 io_stat_errno(const char* path, IoStat* out) {
    *out = IoStat{};
    LocalPath tree;
    if (io_tree_of(path, tree)) return io_tree_stat(tree.c_str(), out);
    OsStat st;
    i32 err = 0;
    if (!os_path_stat(path, &st, &err)) return err == ENOENT || err == ENOTDIR ? 0 : (err ? err : EIO);
    *out = st;
    return 0;
}

bool IoQueue::init(Allocator* storage, u32 max_in_flight, IoBackend backend) {
    entries = mem_push<Pool<IoEntry>>();
    mounts  = mem_push<Array<IoMount>>();
    owned   = mem_push<Array<IoOwned>>();
    if (!entries || !mounts || !owned) {
        KV_ERROR("io", "no memory for the queue");
        mem_free(entries); mem_free(mounts); mem_free(owned);
        entries = nullptr; mounts = nullptr; owned = nullptr;
        return false;
    }
    queued.alloc = completed.alloc = mounts->alloc = storage;
    owned->alloc = storage;
    kv_handle_kind_desc desc{};
    desc.name     = "platform.io";
    desc.type_key = type_key<IoEntry>();
    desc.ctx      = this;
    desc.resolve  = io_resolve;
    desc.describe = io_describe;
    desc.flags    = KV_HANDLE_GENERATIONAL;
    kind = handle_kind_register(desc);
    if (!kind) return false;
    entries->use_kind(kind);
    MemTag tag;
    if (storage) tag = storage->tag;
    // Room for every provider's requests is reserved, not committed: a provider's own
    // count (io_provider.h) and max_files hold each to its share.
    max_files = max_in_flight;
    if (!entries->init(max_in_flight + kIoProviders * kIoProviderRequests, tag)) return false;
    if (backend != IoBackend::Sync) ring = io_ring_create(kRingEntries);
    if (backend == IoBackend::Ring && !ring) KV_WARN("io", "the async ring was asked for and is not available");
    if (!ring) KV_INFO("io", "synchronous reads");
    return true;
}

u32 IoQueue::capacity() const { return entries ? max_files + io_providers_capacity(*this) : 0; }

u32 IoQueue::mount_count() const { return mounts ? mounts->len : 0; }

const PackTable* IoQueue::mount_table(u32 mount) const {
    if (!mounts || mount >= mounts->len || !(*mounts)[mount].is_pack) return nullptr;
    return &(*mounts)[mount].table;
}

void IoQueue::free() {
    io_tree_detach(*this);
    if (!entries) { *this = IoQueue{}; return; } // never set up
    // Tasks first: each is asked to stop, and the workers are joined before anything a
    // task might be using goes.
    io_tasks_stop(*this);
    // Then the providers: the holders' streams closed (each backend told), then each
    // provider stopped, so nothing of theirs runs while the pool goes.
    io_streams_close(*this, nullptr, true);
    io_providers_free(*this);
    // Reads still in the ring: wait for them, then let the normal path free their buffers.
    if (ring) {
        while (io_ring_in_flight(ring) > 0) {
            if (!io_ring_enter(ring, io_ring_in_flight(ring))) break;
            ring_reap(*this);
        }
    }
    if (kind) kv_handle_kind_unregister(kind);
    // Completions nobody reaped: free their data with the allocator they named.
    for (const IoCompletion& c : completed) {
        IoEntry* e = entries->get(c.request);
        if (c.bytes.data) {
            KV_WARN("io", "completion for '%s' was never reaped", e ? e->path.c_str() : "?");
            IoBytes b = c.bytes;
            b.free();
        }
    }
    for (IoOwned& o : *owned) {
        for (const IoCompletion& c : o.done) {
            IoEntry* e = entries->get(c.request);
            if (c.bytes.data) {
                KV_WARN("io", "completion for '%s' was never reaped", e ? e->path.c_str() : "?");
                IoBytes b = c.bytes;
                b.free();
            }
        }
        o.done.free();
    }
    owned->free();
    mem_free(owned);
    for (u32 i = 0; i < entries->len; ++i) {
        if (!entries->is_alive(i)) continue;
        IoEntry& e = entries->items[i];
        if (os_handle_open(e.fd) && !e.in_flight && !e.fd_borrowed) os_file_close(e.fd);
        if (!e.in_flight) drop_write_copy(e); // a write never performed
        if (!e.in_flight) drop_stat_block(e);
        entry_free_path(e);
    }
    close_retired(*this, true);
    for (IoMountChange& ch : changes) ch.at.free();
    changes.free();
    for (IoMount& m : *mounts) {
        if (os_handle_open(m.fd)) os_file_close(m.fd);
        pack_table_free(m.table, mounts->allocator());
        m.free_paths();
    }
    mounts->free();
    mem_free(mounts);
    io_ring_destroy(ring);
    ring = nullptr;
    io_streams_free(*this);
    entries->free();
    mem_free(entries);
    queued.free();
    completed.free();
    *this = IoQueue{};
}

namespace {

// An entry made for a request, queued; or, if the pool is full, its blocks freed and a null
// handle.
Handle queue_entry(IoQueue& q, IoEntry& e) {
    Handle h = io_files_full(q) ? Handle{} : q.entries->create(e);
    if (h.is_null()) {
        drop_write_copy(e);
        entry_free_path(e);
        KV_ERROR("io", "queue full");
        return h;
    }
    q.queued.push(h);
    io_owner_took(q, e.owner);
    return h;
}

// What read_file, write_file and stat_file start from: the request's fields and its path.
// False with a log line if there is no path or no memory for a long one.
bool entry_start(IoQueue& q, IoEntry& e, const char* path, Allocator* alloc, IoPriority priority, u64 user, const char* what) {
    e = IoEntry{};
    e.alloc    = alloc;
    e.priority = priority;
    e.status   = IoStatus::Pending;
    e.user     = user;
    e.fd       = Handle{};
    if (!path || !path[0]) { KV_ERROR("io", "%s with no path", what); return false; }
    if (!entry_set_path(e, path)) return false;
    e.sequence = q.next_sequence++;
    return true;
}

} // namespace

namespace {

// read_file of a path of the tree: read_asset's read of the same file, and for a range, the
// part asked: a directory mount's file read as a range of it; a stored entry a range of the
// archive in place; a deflated one inflated whole, checked, then cut (the CRC is of the whole).
Handle read_tree(IoQueue& q, const IoRequest& req, const char* tree) {
    IoRequest r = req;
    r.path = tree;
    r.offset = 0;
    r.length = 0;
    Handle h = q.read_asset(r);
    if (!req.offset && !req.length) return h;
    IoEntry* e = q.entries->get(h);
    if (!e || e->fail_errno) return h;
    if (!e->ranged) { // a file of a directory mount
        e->ranged = true;
        e->clip = true;
        e->offset = req.offset;
        e->length = req.length;
        return h;
    }
    if (e->method == ZipStored) {
        u64 size = e->length;
        u64 off = req.offset < size ? req.offset : size;
        u64 len = size - off;
        if (req.length && req.length < len) len = req.length;
        e->offset += off;
        e->length = (usize)len;
        e->size = (usize)len;
        e->check = false; // a part: the CRC is the whole entry's
        return h;
    }
    e->cut = true;
    e->cut_offset = req.offset;
    e->cut_length = req.length;
    return h;
}

} // namespace

Handle IoQueue::read_file(const IoRequest& req) {
    LocalPath tree;
    if (io_tree_of(req.path, tree)) return read_tree(*this, req, tree.c_str());
    IoEntry e;
    if (!entry_start(*this, e, req.path, req.alloc, req.priority, req.user, "read")) return Handle{};
    e.owner = req.owner;
    if (req.offset || req.length) {
        e.ranged = true;
        e.clip   = true;
        e.offset = req.offset;
        e.length = req.length;
    }
    return queue_entry(*this, e);
}

Handle IoQueue::stat_file(const IoRequest& req) {
    IoEntry e;
    if (!entry_start(*this, e, req.path, nullptr, req.priority, req.user, "stat")) return Handle{};
    e.owner = req.owner;
    e.stat = true;
    LocalPath tree;
    e.tree = io_tree_of(req.path, tree); // answered from the tree (io_stat_errno), never on the ring
    return queue_entry(*this, e);
}

Handle IoQueue::write_file(const IoWriteRequest& req) {
    if (req.size && !req.data) { KV_ERROR("io", "write of '%s' has no data", req.path ? req.path : "(null)"); return Handle{}; }
    IoEntry e;
    if (!entry_start(*this, e, req.path, req.alloc, req.priority, req.user, "write")) return Handle{};
    e.owner = req.owner;
    e.write    = true;
    LocalPath tree;
    if (io_tree_of(req.path, tree)) e.fail_errno = EROFS; // the tree is read, never written
    e.size     = req.size;
    e.buf      = (u8*)alloc_in(entry_alloc(e), req.size ? req.size : 1);
    if (!e.buf) { KV_ERROR("io", "write of '%s': out of memory", e.path.c_str()); entry_free_path(e); return Handle{}; }
    if (req.size) memcpy(e.buf, req.data, req.size);
    return queue_entry(*this, e);
}

// ---- mounts --------------------------------------------------------------------------------------

namespace {

bool pread_all(Handle fd, void* buf, usize n, u64 at) {
    usize got = 0;
    i32 err = 0;
    while (got < n) {
        i64 r = os_file_read_at(fd, (u8*)buf + got, n - got, at + got, &err);
        if (r <= 0) return false;
        got += (usize)r;
    }
    return true;
}

// A request entry like read_file's, before it is queued.
IoEntry entry_for(IoQueue& q, const IoRequest& req) {
    IoEntry e{};
    e.alloc    = req.alloc;
    e.priority = req.priority;
    e.status   = IoStatus::Pending;
    e.user     = req.user;
    e.owner    = req.owner;
    e.sequence = q.next_sequence++;
    e.fd       = Handle{};
    return e;
}

} // namespace

namespace {
bool archive_open(IoMount& m, Allocator* a, const char* path, u64 base, u64 span, const char* prefix, bool quiet, i32* werr);
} // namespace

namespace {

// A mount's place: absolute, under /assets or /user, no trailing '/'. Empty when it is not.
bool mount_place(const char* at, PathBuf& out) {
    if (!at || !at[0] || path_resolve("/assets", at, out) != PathError::None) { out.clear(); return false; }
    const char* p = out.c_str();
    static const char* const tops[] = {"/assets", "/user"};
    for (const char* top : tops) {
        usize n = strlen(top);
        if (!strncmp(p, top, n) && (p[n] == 0 || p[n] == '/')) return true;
    }
    out.clear();
    return false;
}

// The part of `path` (absolute, resolved) under a mount at `at`; null when it is not under it.
const char* under(const char* path, const PathBuf& at) {
    usize n = at.len();
    if (strncmp(path, at.c_str(), n) != 0 || path[n] != '/') return nullptr;
    return path + n + 1;
}

} // namespace

// A file of a directory mount whatever the case of its path (engine slice 15, P6), into
// `full`: the exact path is tried first (the caller has, with one stat); then, segment by
// segment, a name whose folded form is the segment's. On macOS and Windows, whose file
// systems fold already, the exact try is the answer and nothing here runs. iOS's does not
// fold (an app's container is case-sensitive APFS), so it searches as Linux does.
static bool find_folded(IoMount& m, const char* rel, PathBuf& full) {
#if defined(_WIN32) || (defined(__APPLE__) && !TARGET_OS_IPHONE)
    (void)m; (void)rel; (void)full;
    return false;
#else
    if (!m.folds) { m.folds = (Array<IoMount::DirNames>*)mem_alloc(sizeof(Array<IoMount::DirNames>)); if (!m.folds) return false; *m.folds = Array<IoMount::DirNames>{}; }
    full.set(m.path.c_str(), m.path.len()); // '/' ended
    LocalPath seg, dir;
    for (const char* p = rel; *p;) {
        const char* end = strchr(p, '/');
        usize n = end ? (usize)(end - p) : strlen(p);
        seg.set(p, n);
        p += n + (end ? 1 : 0);
        dir.set(full.c_str(), full.len() > 1 ? full.len() - 1 : full.len()); // without its '/'
        // As written, first: a later segment's case may be all that is wrong.
        u32 base = full.len();
        full.append(seg.c_str(), seg.len());
        OsStat st;
        if (os_path_stat(full.c_str(), &st)) { if (*p) full.append('/'); continue; }
        full.truncate(base);
        if (!os_path_stat(dir.c_str(), &st) || st.kind != OsPathKind::Dir) return false;
        IoMount::DirNames* d = nullptr;
        for (IoMount::DirNames& x : *m.folds) if (!strcmp(x.dir.c_str(), dir.c_str())) { d = &x; break; }
        if (!d) { m.folds->push(IoMount::DirNames{}); d = &m.folds->last(); d->dir.set(dir.c_str()); d->mtime_ns = -1; d->racy = false; }
        // Listed once, again when the directory changes. A file system's times move in ticks
        // (a jiffy on a kernel before 6.13, as Android's 6.6 is; 2 s on FAT), so a name added
        // in the tick the listing was made leaves the time as it was: a listing made within
        // 2 s of the directory's time is not trusted, and a miss lists it again (git's
        // "racy" entries). Seen in the Android emulator: mount_test's Late.png.
        if (d->mtime_ns != st.mtime_ns || d->racy) {
            d->names.clear();
            os_dir_each(dir.c_str(), [](void* user, const char* name) {
                Array<char>& names = *(Array<char>*)user;
                usize k = strlen(name) + 1;
                memcpy(names.push_n(k), name, k);
            }, &d->names);
            d->mtime_ns = st.mtime_ns;
            timespec now{};
            clock_gettime(CLOCK_REALTIME, &now);
            d->racy = (i64)now.tv_sec * 1000000000ll + now.tv_nsec - st.mtime_ns < 2000000000ll;
        }
        const char* found = nullptr;
        for (u32 at = 0; at < d->names.len; at += (u32)strlen(d->names.data + at) + 1)
            if (utf8_fold_equal(d->names.data + at, seg.c_str())) { found = d->names.data + at; break; }
        if (!found) return false;
        full.append(found);
        if (*p) full.append('/');
    }
    return os_path_kind(full.c_str()) == OsPathKind::File;
#endif
}

i32 io_tree_path(const char* text, PathBuf& out) {
    if (!text || !text[0] || path_resolve("/assets", text, out) != PathError::None || out.len() <= 1) { out.clear(); return EINVAL; }
    return 0;
}

namespace {
void archive_close(IoMount& m, Allocator* a);
} // namespace

bool IoQueue::mount(const char* src, const char* at, u32 flags, i32* err) { return mount(src, at, flags, IoMountCaps{}, err); }

bool IoQueue::mount(const char* src, const char* at, u32 flags, const IoMountCaps& caps, i32* err) {
    IoMount m{};
    if (!mount_place(at, m.at)) { KV_ERROR("io", "mount: '%s' is not a place under /assets or /user", at ? at : "?"); if (err) *err = EINVAL; m.free_paths(); return false; }
    OsPathKind k = src ? os_path_kind(src) : OsPathKind::None;
    if (k == OsPathKind::File) { // a pack
        m.at.free();
        IoMount pm{};
        if (!archive_open(pm, mounts->allocator(), src, 0, 0, nullptr, false, err)) return false;
        // What the archive claims as a whole, against its caps: refused at mount.
        u64 total = 0;
        for (u32 i = 0; i < pm.table.count; ++i) total += pm.table.entries[i].size;
        u64 claimed = (u64)pm.table.count + pm.table.skipped;
        if (claimed > caps.entries || total > caps.total_bytes) {
            KV_WARN("io", "mount: '%s' refused: %llu entries claiming %llu bytes, past its caps of %u entries and %llu bytes", src,
                    (unsigned long long)claimed, (unsigned long long)total, caps.entries, (unsigned long long)caps.total_bytes);
            archive_close(pm, mounts->allocator());
            if (err) *err = EFBIG;
            return false;
        }
        pm.caps = caps;
        mount_place(at, pm.at);
        pm.held = (flags & IoMountHeld) != 0; // a pack's entries are all inside it
        if (flags & IoMountWatch) { // its file looked at again from time to time (the pump), read again when it changes
            OsStat st;
            pm.watch = true;
            if (os_path_stat(src, &st)) { pm.watched_mtime = st.mtime_ns; pm.watched_size = st.size; }
            pm.next_check = time_now() + kWatchEvery;
        }
        {
            TreeGuard g(this);
            mounts->push(pm);
        }
        if (pm.at.len() != 7) KV_INFO("io", "  at %s", pm.at.c_str());
        return true;
    }
    if (k != OsPathKind::Dir) { KV_WARN("io", "mount: '%s' is neither a directory nor a pack", src ? src : "?"); if (err) *err = ENOTDIR; m.free_paths(); return false; }
    m.path.set(src, mounts->allocator());
    if (m.path.len() && m.path.c_str()[m.path.len() - 1] != '/') m.path.append('/');
    m.is_pack = false;
    if (flags & IoMountHeld) {
        LocalPath real;
        if (!os_real_path(src, real)) { KV_ERROR("io", "mount: '%s' has no real path to hold it to", src); if (err) *err = ENOENT; m.free_paths(); return false; }
        m.held = true;
        m.real.set(real.c_str(), mounts->allocator());
        if (m.real.len() && m.real.c_str()[m.real.len() - 1] != '/') m.real.append('/');
    }
    {
        TreeGuard g(this);
        mounts->push(m);
    }
    if (m.held) KV_INFO("io", "mounted directory %s at %s, held inside %s", m.path.c_str(), m.at.c_str(), m.real.c_str());
    else KV_INFO("io", "mounted directory %s%s%s", m.path.c_str(), m.at.len() != 7 ? " at " : "", m.at.len() != 7 ? m.at.c_str() : "");
    return true;
}

bool IoQueue::mount_dir(const char* dir, i32* err) { return mount(dir, "/assets", 0, err); }

bool IoQueue::unmount(const char* at) {
    LocalPath place;
    if (!at || !mounts || !mount_place(at, place)) return false;
    TreeGuard g(this);
    for (u32 i = mounts->len; i-- > 0;) {
        IoMount& m = (*mounts)[i];
        if (strcmp(m.at.c_str(), place.c_str()) != 0) continue;
        KV_INFO("io", "unmounted %s %s (at %s)", m.is_pack ? "pack" : "directory", m.path.c_str(), m.at.c_str());
        if (m.is_pack) {
            // A read queued or in flight borrows the pack's file: it is closed once none does.
            if (os_handle_open(m.fd)) { if (fd_borrowed(*this, m.fd)) retired_fds.push(m.fd); else os_file_close(m.fd); }
            pack_table_free(m.table, mounts->allocator());
        }
        m.free_paths();
        for (u32 j = i + 1; j < mounts->len; ++j) (*mounts)[j - 1] = (*mounts)[j];
        mounts->pop();
        return true;
    }
    return false;
}

namespace {

// Opens an archive (a whole file, or `span` bytes at `base` inside one) and reads its
// table into `m`, allocating from `a`. What a mount is, without a queue to hold it:
// mount_pack_at pushes it, io_read_bundled and io_archive_entry use it as it is.
// *werr (if given) is the errno of a failure: the OS's for a file that cannot be opened or
// read, EILSEQ for one that is not a usable zip.
bool archive_open(IoMount& m, Allocator* a, const char* path, u64 base, u64 span, const char* prefix, bool quiet, i32* werr) {
    m.base = base;
    if (!path) { KV_ERROR("io", "mount: no pack path"); if (werr) *werr = ENOENT; return false; }
    i32 err = 0;
    Handle fd = os_file_open(path, false, &err);
    if (!os_handle_open(fd)) { KV_WARN("io", "mount: cannot open '%s': %s", path, os_error_text(err)); if (werr) *werr = err; return false; }
    const char* why = nullptr;
    ZipTail tail;
    u8* buf = nullptr;
    usize buf_len = 0;
    auto give_up = [&](const char* reason) {
        KV_WARN("io", "mount: '%s' is not a usable zip: %s", path, reason);
        if (werr) *werr = err ? err : EILSEQ;
        free_in(a, buf, buf_len ? buf_len : 1);
        pack_table_free(m.table, a);
        os_file_close(fd);
        return false;
    };
    // The prefix last, after every failure: a mount that failed keeps nothing.
    u64 size = 0;
    if (!os_file_size(fd, &size, &err)) return give_up(os_error_text(err));
    // An archive inside the file: every offset below is the archive's own, read at base.
    if (base > size || span > size - base) return give_up("the archive runs past the end of the file");
    size = span ? span : size - base;
    auto rd = [&](void* to, usize n, u64 at) { return pread_all(fd, to, n, base + at); };
    // The tail, then the Zip64 end record if the tail points at one.
    buf_len = size < KV_ZIP_TAIL_MAX ? (usize)size : KV_ZIP_TAIL_MAX;
    buf = (u8*)alloc_in(a, buf_len ? buf_len : 1);
    if (!buf || !rd(buf, buf_len, size - buf_len)) return give_up("cannot read the end");
    if (!zip_find_end(buf, buf_len, size - buf_len, &tail, &why)) return give_up(why);
    if (tail.trailing && !quiet) KV_INFO("io", "mount: '%s': %llu bytes after the zip's end record, passed over", path, (unsigned long long)tail.trailing);
    if (tail.needs_zip64) {
        u8 rec[56];
        if (tail.zip64_end + sizeof rec > size || !rd(rec, sizeof rec, tail.zip64_end)) return give_up("cannot read the Zip64 end");
        if (!zip_read_zip64_end(rec, sizeof rec, &tail, &why)) return give_up(why);
    }
    free_in(a, buf, buf_len ? buf_len : 1);
    buf = nullptr; buf_len = 0;
    if (tail.cd_offset + tail.cd_size > size) return give_up("the central directory runs past the end");
    // The central directory.
    buf_len = (usize)tail.cd_size;
    buf = (u8*)alloc_in(a, buf_len ? buf_len : 1);
    if (!buf || !rd(buf, buf_len, tail.cd_offset)) return give_up("cannot read the central directory");
    if (!zip_read_central(buf, buf_len, tail, a, &m.table, &why)) return give_up(why);
    free_in(a, buf, buf_len ? buf_len : 1);
    buf = nullptr; buf_len = 0;
    // The index, if this is a pack and the archive has not changed since.
    const char* index_note = "no index";
    if (const PackEntry* ie = pack_find(m.table, KV_PACK_INDEX_NAME)) {
        u8 hdr[30];
        u64 data_at = 0; usize need = 0;
        PackTable indexed;
        if (ie->method == ZipStored && rd(hdr, sizeof hdr, ie->header_offset)) {
            zip_local_data_offset(hdr, sizeof hdr, ie->header_offset, &data_at, &need);
            if (need) data_at = ie->header_offset + need;
            // Its size is the archive's word: checked against the file before it is allocated.
            bool fits = need && ie->size == ie->csize && data_at <= size && ie->size <= size - data_at;
            buf_len = fits ? (usize)ie->size : 0;
            buf = fits ? (u8*)alloc_in(a, buf_len ? buf_len : 1) : nullptr;
            if (fits && buf && rd(buf, buf_len, data_at) && crc32(0, buf, buf_len) == ie->crc &&
                kpak_read_index(buf, buf_len, tail, a, &indexed, &why)) {
                pack_table_free(m.table, a);
                m.table = indexed;
                index_note = "indexed";
            } else {
                index_note = "index refused";
                KV_WARN("io", "mount: '%s': index refused (%s); reading it as a plain zip", path, why ? why : "unreadable");
            }
            free_in(a, buf, buf_len ? buf_len : 1);
            buf = nullptr; buf_len = 0;
        }
    }
    m.path.set(path, a);
    if (prefix) m.prefix.set(prefix, a);
    m.is_pack = true;
    pack_fold_index(m.table, a); // a path found whatever its case (engine slice 15, P6)
    m.fd = fd;
    const PackTable& t = m.table;
    char names[160] = "";
    if (t.skipped || t.duplicates || t.not_utf8)
        format(names, sizeof names, "; names: %u skipped (unsafe or empty), %u duplicated (the last kept), %u not UTF-8 (read as CP437)",
                 t.skipped, t.duplicates, t.not_utf8);
    // An unsafe name is a sign of a hostile archive: each of the first few said by name.
    if (!quiet && t.refused_count) {
        u32 shown = 0;
        for (const char* p = t.refused.data; p && p < t.refused.data + t.refused.len; p += strlen(p) + 1, ++shown)
            KV_WARN("io", "mount: '%s': an entry named '%s' is outside the archive (absolute, a drive, or '..'): not listed, not read", path, p);
        if (t.refused_count > shown) KV_WARN("io", "mount: '%s': %u more such entries", path, t.refused_count - shown);
    }
    char where[160] = "";
    if (base || !m.prefix.empty())
        format(where, sizeof where, " (%s%.100s%s%s)", !m.prefix.empty() ? "under " : "", m.prefix.c_str(), base && !m.prefix.empty() ? ", " : "", base ? "an archive inside it" : "");
    if (!quiet)
        KV_INFO("io", "mounted pack %s%s: %u entries, %s, %u deflated, %u unaligned, %u unsupported%s", path, where, t.count, index_note,
                t.deflated, t.unaligned, t.unsupported, names);
    return true;
}

void archive_close(IoMount& m, Allocator* a) {
    pack_table_free(m.table, a);
    m.free_paths();
    if (os_handle_open(m.fd)) os_file_close(m.fd);
    m.fd = Handle{};
}

} // namespace

bool IoQueue::mount_pack(const char* path, const char* prefix, i32* err) { return mount_pack_at(path, 0, 0, prefix, err); }

bool IoQueue::mount_pack_at(const char* path, u64 base, u64 span, const char* prefix, i32* err) {
    IoMount m{};
    if (!archive_open(m, mounts->allocator(), path, base, span, prefix, false, err)) return false;
    m.at.set("/assets", mounts->allocator());
    TreeGuard g(this);
    mounts->push(m);
    return true;
}

namespace {

// One entry of a mounted archive, read now: for io_read_bundled and io_archive_entry, which
// run before there is a queue or beside it. The data's place comes from the local header.
bool entry_data_at(const IoMount& m, const PackEntry& pe, u64* at) {
    if (pe.data_offset) { *at = m.base + pe.data_offset; return true; }
    u8 hdr[30];
    u64 unused = 0; usize need = 0;
    if (!pread_all(m.fd, hdr, sizeof hdr, m.base + pe.header_offset)) return false;
    zip_local_data_offset(hdr, sizeof hdr, pe.header_offset, &unused, &need);
    if (!need) return false;
    *at = m.base + pe.header_offset + need;
    return true;
}

// The program's own archive (os_bundle_archive), opened at its first use and kept for the
// process's life.
constinit IoMount g_bundle;
constinit int     g_bundle_state = 0; // 0 not tried, 1 open, -1 failed

IoMount* bundle_mount() {
    if (g_bundle_state == 0) {
        const char* archive = os_bundle_archive();
        g_bundle_state = archive && archive_open(g_bundle, mem_general(), archive, 0, 0, kBundlePrefix, true, nullptr) ? 1 : -1;
    }
    return g_bundle_state == 1 ? &g_bundle : nullptr;
}

} // namespace

void io_bundle_close() {
    if (g_bundle_state == 1) archive_close(g_bundle, mem_general());
    g_bundle = IoMount{};
    g_bundle_state = 0;
}

namespace {
bool read_entry_now(const IoMount& m, const PackEntry& pe, const char* name, IoBytes* out, Allocator* alloc, i32* err);
} // namespace

bool io_read_bundled(const char* name, IoBytes* out, Allocator* alloc, i32* err) {
    BlockingCall blocking("io_read_bundled", name);
    *out = IoBytes{};
    i32 unused = 0;
    if (!err) err = &unused;
    if (!os_bundle_archive()) {
        LocalPath path;
        if (!os_base_path(path)) path.clear();
        path.append(name);
        return io_read_file(path.c_str(), out, alloc, err);
    }
    IoMount* m = bundle_mount();
    LocalPath norm, full;
    if (!m) { *err = EIO; return false; }
    if (!pack_normalize(name, norm)) { *err = EINVAL; return false; }
    full.set(m->prefix.c_str());
    full.append(norm.c_str(), norm.len());
    const PackEntry* pe = pack_find(m->table, full.c_str());
    if (!pe) { *err = ENOENT; return false; }
    return read_entry_now(*m, *pe, name, out, alloc, err);
}

namespace {

// One entry of a mounted archive, read whole now, checked, NUL-ended past its size: for
// io_read_bundled and IoQueue::read_now. Each failure is logged by `name`; *err says which
// kind it was.
bool read_entry_now(const IoMount& mount, const PackEntry& entry, const char* name, IoBytes* out, Allocator* alloc, i32* err) {
    const IoMount* m = &mount; // as io_read_bundled had them
    const PackEntry* pe = &entry;
    u64 at = 0;
    if (pe->flags & PackEntryUnsupported) { *err = ENOTSUP; return false; }
    if (io_entry_over_caps(*m, const_cast<PackEntry&>(entry), name)) { *err = EFBIG; return false; }
    if (!entry_data_at(*m, *pe, &at)) { *err = ENOTSUP; return false; }
    Allocator* a = alloc ? alloc : mem_general();
    u8* data = (u8*)a->alloc(a, (usize)pe->size + 1, 16);
    if (!data) { *err = ENOMEM; return false; }
    // Each failure is logged here, by the entry's name; *err says which kind it was.
    *err = 0;
    if (pe->method == ZipStored) {
        if (pe->csize != pe->size) { KV_WARN("io", "bundled '%s': stored, but %llu bytes packed for %llu unpacked", name, (unsigned long long)pe->csize, (unsigned long long)pe->size); *err = EILSEQ; }
        else if (!pread_all(m->fd, data, (usize)pe->size, at)) { KV_WARN("io", "bundled '%s': the archive ends inside its %llu bytes", name, (unsigned long long)pe->size); *err = EIO; }
    } else {
        u8* packed = (u8*)alloc_in(mem_general(), (usize)pe->csize + 1);
        if (!packed) *err = ENOMEM;
        else if (!pread_all(m->fd, packed, (usize)pe->csize, at)) { KV_WARN("io", "bundled '%s': the archive ends inside its %llu packed bytes", name, (unsigned long long)pe->csize); *err = EIO; }
        else {
            InflateOut r = inflate_raw(packed, (usize)pe->csize, data, (usize)pe->size);
            if (r.result != InflateResult::Ok || r.produced != pe->size) {
                KV_WARN("io", "bundled '%s': inflating gave %llu of %llu bytes (%s)", name, (unsigned long long)r.produced, (unsigned long long)pe->size, inflate_result_name(r.result));
                *err = EILSEQ;
            }
        }
        free_in(mem_general(), packed, (usize)pe->csize + 1);
    }
    if (!*err && crc32(0, data, (usize)pe->size) != pe->crc) { KV_WARN("io", "bundled '%s': CRC-32 mismatch", name); *err = EILSEQ; }
    if (*err) { a->free(a, data, (usize)pe->size + 1); return false; }
    data[pe->size] = 0;
    out->data = data;
    out->size = (usize)pe->size;
    out->alloc = a;
    return true;
}

} // namespace

bool io_archive_entry(const char* archive, const char* name, u64* offset, u64* size, i32* err) {
    BlockingCall blocking("io_archive_entry", archive);
    IoMount m{};
    if (!archive_open(m, mem_general(), archive, 0, 0, nullptr, true, err)) return false;
    LocalPath norm;
    const PackEntry* pe = pack_normalize(name, norm) ? pack_find(m.table, norm.c_str()) : nullptr;
    bool ok = pe && pe->method == ZipStored && pe->csize == pe->size && entry_data_at(m, *pe, offset);
    if (ok) *size = pe->size;
    else if (err) *err = pe ? EINVAL : ENOENT; // deflated, or not there
    archive_close(m, mem_general());
    return ok;
}

namespace {

// Where a tree path is a file, as read_asset and locate find it: the mounts the newest first,
// a path under each one's place, whatever its case (P6). The mount's index, with `full` the
// file (a directory's) or the pack and its entry (for logs) and *pe the entry; or -1 with
// *err: ENOENT, or EACCES for a held directory's link out of it.
i32 find_file(IoQueue& q, const char* tree, PathBuf& full, PackEntry** pe, i32* err) {
    LocalPath real;
    *pe = nullptr;
    *err = ENOENT;
    for (u32 i = q.mounts->len; i-- > 0;) {
        IoMount& m = (*q.mounts)[i];
        const char* rel = under(tree, m.at);
        if (!rel) continue; // not under this mount's place
        if (!m.is_pack) {
            full.set(m.path.c_str(), m.path.len());
            full.append(rel);
            if (os_path_kind(full.c_str()) != OsPathKind::File && !find_folded(m, rel, full)) continue;
            if (m.held) { // held to its directory: a link out of it is refused
                if (!os_real_path(full.c_str(), real) || strncmp(real.c_str(), m.real.c_str(), m.real.len()) != 0) {
                    KV_WARN("io", "'%s' is outside its mount %s (%s): refused", tree, m.at.c_str(), m.real.c_str());
                    *err = EACCES;
                    return -1;
                }
            }
            *err = 0;
            return (i32)i;
        }
        const char* in_archive = rel;
        if (!m.prefix.empty()) { full.set(m.prefix.c_str(), m.prefix.len()); full.append(rel); in_archive = full.c_str(); }
        PackEntry* found = const_cast<PackEntry*>(pack_find_folded(m.table, in_archive)); // whatever its case (P6)
        if (!found) continue;
        full.setf("%s:%s", m.path.c_str(), rel);
        *pe = found;
        *err = 0;
        return (i32)i;
    }
    return -1;
}

} // namespace

Handle IoQueue::read_asset(const IoRequest& req) {
    LocalPath tree, full;
    IoEntry e = entry_for(*this, req);
    if (io_tree_path(req.path, tree) != 0) {
        entry_set_path(e, req.path ? req.path : "(null)");
        e.fail_errno = EINVAL;
        return queue_entry(*this, e);
    }
    entry_set_path(e, tree.c_str());
    PackEntry* pe = nullptr;
    i32 err = 0;
    TreeGuard g(this); // a worker's lookup in the same table may be filling a directory's names
    i32 at = find_file(*this, tree.c_str(), full, &pe, &err);
    e.fail_errno = err;
    if (at < 0) return queue_entry(*this, e);
    IoMount& m = (*mounts)[(u32)at];
    entry_set_path(e, full.c_str());
    if (!pe) return queue_entry(*this, e); // a directory's file, read as read_file reads one
    if (pe->flags & PackEntryUnsupported) { e.fail_errno = ENOTSUP; return queue_entry(*this, e); }
    if (io_entry_over_caps(m, *pe, full.c_str())) { e.fail_errno = EFBIG; return queue_entry(*this, e); }
    if (pe->method == ZipStored && pe->csize != pe->size) { // a stored entry's two sizes are one
        KV_WARN("io", "'%s': stored, but %llu bytes packed for %llu unpacked", full.c_str(), (unsigned long long)pe->csize, (unsigned long long)pe->size);
        e.fail_errno = EILSEQ;
        return queue_entry(*this, e);
    }
    if (!pe->data_offset) { // a plain zip: the local header says where the data is
        u8 hdr[30];
        u64 unused = 0; usize need = 0;
        ++header_reads;
        if (!pread_all(m.fd, hdr, sizeof hdr, m.base + pe->header_offset)) { e.fail_errno = EIO; return queue_entry(*this, e); }
        zip_local_data_offset(hdr, sizeof hdr, pe->header_offset, &unused, &need);
        if (!need) { e.fail_errno = EILSEQ; return queue_entry(*this, e); }
        pe->data_offset = pe->header_offset + need;
    }
    e.ranged      = true;
    e.fd_borrowed = true;
    e.fd          = m.fd;
    e.offset      = m.base + pe->data_offset;
    e.length      = (usize)pe->csize;
    e.size        = e.length;
    e.method      = pe->method;
    e.unpacked    = (usize)pe->size;
    e.crc         = pe->crc;
    e.check       = true; // every build: an archive's bytes are checked before they are used (Z1)
    ++pack_reads;
    return queue_entry(*this, e);
}

// ---- the tree as a person looks at it (the CLI) ---------------------------------------------------

i32 IoQueue::locate(const char* path, u64* size, i32* err) {
    BlockingMeant meant; // a person's request (the CLI)
    i32 unused = 0;
    if (!err) err = &unused;
    LocalPath tree, full;
    if (!mounts || io_tree_path(path, tree) != 0) { *err = EINVAL; return -1; }
    PackEntry* pe = nullptr;
    TreeGuard g(this);
    i32 at = find_file(*this, tree.c_str(), full, &pe, err);
    if (at >= 0 && size) {
        if (pe) *size = pe->size;
        else { OsStat st; *size = os_path_stat(full.c_str(), &st) ? st.size : 0; }
    }
    return at;
}

bool IoQueue::read_now(const char* path, IoBytes* out, Allocator* alloc, i32* err) {
    BlockingMeant meant; // a person's request (the CLI)
    *out = IoBytes{};
    i32 unused = 0;
    if (!err) err = &unused;
    LocalPath tree, full;
    if (!mounts || io_tree_path(path, tree) != 0) { *err = EINVAL; return false; }
    PackEntry* pe = nullptr;
    TreeGuard g(this);
    i32 at = find_file(*this, tree.c_str(), full, &pe, err);
    if (at < 0) return false;
    if (!pe) return io_read_file(full.c_str(), out, alloc, err);
    return read_entry_now((*mounts)[(u32)at], *pe, full.c_str(), out, alloc, err);
}

void IoQueue::list_now(u32 mount, const char* dir, void (*fn)(void* user, const char* name, u64 size), void* user) {
    BlockingMeant meant; // a person's request (the CLI)
    TreeGuard g(this);
    if (!mounts || mount >= mounts->len) return;
    IoMount& m = (*mounts)[mount];
    LocalPath tree, rel;
    if (path_resolve("/", dir, tree) != PathError::None) return;
    if (strcmp(tree.c_str(), m.at.c_str()) != 0) {
        const char* r = under(tree.c_str(), m.at);
        if (!r) return;
        rel.set(r);
        rel.append('/');
    }
    if (!m.is_pack) {
        struct Each { void (*fn)(void*, const char*, u64); void* user; };
        Each each{fn, user};
        LocalPath full;
        full.setf("%s%s", m.path.c_str(), rel.c_str());
        os_dir_each_stat(full.c_str(), [](void* u, const char* name, const OsStat& st) {
            Each& x = *(Each*)u;
            if (st.kind == OsPathKind::Dir) { LocalPath d; d.setf("%s/", name); x.fn(x.user, d.c_str(), 0); }
            else if (st.kind == OsPathKind::File) x.fn(x.user, name, st.size);
        }, &each);
        return;
    }
    LocalPath want, name;
    want.setf("%s%s", m.prefix.c_str(), rel.c_str());
    Map<u64, u32> dirs_said; // a directory only entries' names have: named once, not once an entry under it
    for (u32 i = 0; i < m.table.count; ++i) {
        const PackEntry& pe = m.table.entries[i];
        const char* n = m.table.names + pe.name_off;
        if (pe.name_len < want.len() || strncmp(n, want.c_str(), want.len()) != 0) continue;
        const char* rest = n + want.len();
        if (!*rest) continue;
        const char* slash = strchr(rest, '/');
        if (slash) {
            name.set(rest, (usize)(slash - rest) + 1);
            u64 hd = utf8_fold_hash(name.c_str());
            if (dirs_said.find(hd)) continue;
            dirs_said.set(hd, 1);
            fn(user, name.c_str(), 0);
        }
        else fn(user, rest, pe.size);
    }
    dirs_said.free();
}

const char* IoQueue::mount_place_of(u32 mount) const { return mounts && mount < mounts->len ? (*mounts)[mount].at.c_str() : nullptr; }
const char* IoQueue::mount_source(u32 mount) const { return mounts && mount < mounts->len ? (*mounts)[mount].path.c_str() : nullptr; }

namespace {

// One directory level: entries sorted by name, then files reported and directories walked.
// What each entry is, its size and time come with the listing (os_dir_each_stat): on
// Windows nothing is asked of a file, where asking twice (what it is, then its stat) was
// most of a big tree's scan.
struct ListEntry { char* name; OsStat st; };
// A listing's names, and whether the heap refused one: the OS's callback cannot stop.
struct StatListing { Array<ListEntry> entries; bool refused = false; };

int compare_entries(const void* a, const void* b) { return strcmp(((const ListEntry*)a)->name, ((const ListEntry*)b)->name); }

void collect_entry(void* user, const char* name, const OsStat& st) {
    if (name[0] == '.') return;
    StatListing* l = (StatListing*)user;
    usize n = strlen(name);
    char* copy = l->refused ? nullptr : (char*)alloc_in(mem_general(), n + 1);
    if (!copy || !l->entries.try_push(ListEntry{copy, st})) {
        if (copy) free_in(mem_general(), copy, n + 1);
        l->refused = true;
        return;
    }
    memcpy(copy, name, n + 1);
}

i32 walk(PathBuf& full, usize root_len, bool (*fn)(void*, const char*, const IoStat&), void* user, bool* stop, i32* err = nullptr) {
    StatListing listing;
    Array<ListEntry>& entries = listing.entries;
    i32 why = 0;
    bool listed = os_dir_each_stat(full.c_str(), collect_entry, &listing, &why);
    if (!listed || listing.refused) {
        for (const ListEntry& e : entries) free_in(mem_general(), e.name, strlen(e.name) + 1);
        entries.free();
        if (err) *err = !listed ? (why ? why : EIO) : ENOMEM;
        return -1;
    }
    if (entries.len > 1) kv::sort(entries.data, entries.len, sizeof(ListEntry), compare_entries);
    i32 count = 0;
    u32 len = full.len();
    for (const ListEntry& e : entries) {
        usize n = strlen(e.name);
        if (!*stop) {
            full.append('/');
            full.append(e.name, n);
            if (e.st.kind == OsPathKind::Dir) { i32 sub = walk(full, root_len, fn, user, stop); if (sub > 0) count += sub; }
            else if (e.st.kind == OsPathKind::File) {
                ++count;
                IoStat st;
                st.kind     = IoKind::File;
                st.size     = e.st.size;
                st.mtime_ns = e.st.mtime_ns;
                if (!fn(user, full.c_str() + root_len + 1, st)) *stop = true;
            }
            full.truncate(len);
        }
        free_in(mem_general(), e.name, n + 1);
    }
    entries.free();
    return count;
}

struct NameOnly { bool (*fn)(void*, const char*); void* user; };
bool name_only(void* user, const char* relative, const IoStat&) { NameOnly* c = (NameOnly*)user; return c->fn(c->user, relative); }

} // namespace

i32 io_list_files_stat(const char* dir, bool (*fn)(void* user, const char* relative, const IoStat& st), void* user, i32* err) {
    BlockingCall blocking("io_list_files", dir);
    LocalPath tree;
    if (io_tree_of(dir, tree)) return io_tree_walk(tree.c_str(), fn, user, err);
    usize n = dir ? strlen(dir) : 0;
    if (!n) { if (err) *err = ENOENT; return -1; }
    LocalPath full(dir);
    while (n > 1 && full.c_str()[n - 1] == '/') full.truncate((u32)--n);
    bool stop = false;
    return walk(full, n, fn, user, &stop, err);
}

i32 io_list_files(const char* dir, bool (*fn)(void* user, const char* relative), void* user, i32* err) {
    BlockingCall blocking("io_list_files", dir);
    NameOnly c{fn, user};
    return io_list_files_stat(dir, name_only, &c, err);
}

namespace {

// A listing gathered whole, then sorted: names in one block of text, by offset, since the
// block moves as it grows.
struct DirItem { u32 at; IoDirEntry e; };
struct DirList { Array<char> text; Array<DirItem> items; u32 flags; };

void dir_collect(void* user, const OsDirEntry& oe) {
    DirList* l = (DirList*)user;
    if (oe.hidden && !(l->flags & IoListHidden)) return;
    u32 len = (u32)strlen(oe.name);
    DirItem it{l->text.len, IoDirEntry{}};
    memcpy(l->text.push_n(len + 1), oe.name, len + 1);
    it.e.st          = oe.st;
    it.e.is_link     = oe.is_link;
    it.e.hidden      = oe.hidden;
    it.e.utf8        = utf8_valid(oe.name, len);
    l->items.push(it);
}

int dir_item_cmp(const void* a, const void* b, void* ctx) {
    const char* t = (const char*)ctx;
    return strcmp(t + ((const DirItem*)a)->at, t + ((const DirItem*)b)->at);
}

} // namespace

bool io_list_dir(const char* dir, u32 flags, bool (*fn)(void* user, const IoDirEntry& e), void* user, i32* err) {
    BlockingCall blocking("io_list_dir", dir);
    if (!dir || !dir[0]) { if (err) *err = ENOENT; return false; }
    LocalPath tree;
    if (io_tree_of(dir, tree)) return io_tree_list(tree.c_str(), flags, fn, user, err);
    DirList l{};
    l.flags = flags;
    i32 e = 0;
    bool ok = os_dir_list(dir, (flags & IoListSizes) != 0, dir_collect, &l, &e);
    if (ok) {
        if (l.items.len > 1) kv::sort(l.items.data, l.items.len, sizeof(DirItem), dir_item_cmp, l.text.data);
        for (DirItem& it : l.items) {
            it.e.name = l.text.data + it.at;
            if (!fn(user, it.e)) break;
        }
    } else if (err) {
        *err = e ? e : EIO;
    }
    l.text.free();
    l.items.free();
    return ok;
}

bool io_read_each(const char* path, bool (*fn)(void* user, const u8* data, usize n), void* user, usize chunk, i32* err) {
    BlockingCall blocking("io_read_each", path);
    LocalPath tree;
    if (io_tree_of(path, tree)) { // read whole from the tree, then handed on in pieces
        IoBytes b;
        if (!io_tree_read(tree.c_str(), &b, nullptr, err)) return false;
        usize step = chunk ? chunk : b.size;
        bool more = true;
        for (usize at = 0; more && at < b.size; at += step) more = fn(user, b.data + at, b.size - at < step ? b.size - at : step);
        b.free();
        return true;
    }
    i32 e = 0;
    Handle f = os_file_open(path, false, &e);
    if (!os_handle_open(f)) { if (err) *err = e; return false; }
    if (!chunk) chunk = 1u << 20;
    // A buffer the size of the file, up to `chunk`, and on the stack when it is small:
    // a tool hashing ten thousand small files from a dozen threads must not map and unmap
    // a megabyte for each (every unmap stops each core the process runs on).
    u64 size = 0;
    if (os_file_size(f, &size, &e) && size < chunk) chunk = size ? (usize)size : 1;
    u8 small[16384];
    u8* buf = chunk <= sizeof small ? small : (u8*)mem_alloc(chunk);
    bool ok = buf != nullptr;
    if (!ok) e = ENOMEM;
    for (u64 at = 0; ok;) {
        i64 n = os_file_read_at(f, buf, chunk, at, &e);
        if (n < 0) { ok = false; break; }
        if (n == 0 || !fn(user, buf, (usize)n)) break;
        at += (u64)n;
    }
    if (buf != small) mem_free(buf);
    os_file_close(f);
    if (!ok && err) *err = e;
    return ok;
}

namespace {
struct CopyCtx { Handle to; Sha256* hash; i32 err; };
bool copy_piece(void* user, const u8* data, usize n) {
    CopyCtx& c = *(CopyCtx*)user;
    if (c.hash) c.hash->update(data, n);
    while (n) {
        i64 w = os_file_write(c.to, data, n, &c.err);
        if (w <= 0) { if (!c.err) c.err = EIO; return false; }
        data += w; n -= (usize)w;
    }
    return true;
}
} // namespace

bool io_copy_file(const char* from, const char* to, u8 hash[32], i32* err) {
    BlockingCall blocking("io_copy_file", from);
    { LocalPath tree_; if (io_tree_of(to, tree_)) { if (err) *err = EROFS; return false; } } // the tree is read, never written
    i32 e = 0;
    Handle out = os_file_open(to, true, &e);
    if (!os_handle_open(out)) { if (err) *err = e; return false; }
    Sha256 h;
    h.init();
    CopyCtx c{out, hash ? &h : nullptr, 0};
    bool ok = io_read_each(from, copy_piece, &c, 0, &e) && !c.err;
    os_file_close(out);
    if (!ok) { if (err) *err = c.err ? c.err : e; return false; }
    if (hash) h.finish(hash);
    return true;
}

bool io_make_dirs(const char* path, i32* err) {
    BlockingCall blocking("io_make_dirs", path);
    { LocalPath tree_; if (io_tree_of(path, tree_)) { if (err) *err = EROFS; return false; } } // the tree is read, never written
    // A copy to cut, on the stack when it fits and from the heap when not: a path is as
    // long as the OS allows, as everywhere else in io.
    char small[1024];
    usize n = path ? strlen(path) : 0;
    if (!n) { if (err) *err = ENOENT; return false; }
    char* p = n < sizeof small ? small : (char*)mem_alloc(n + 1);
    if (!p) { if (err) *err = ENOMEM; return false; }
    struct Free { char* p; char* small; ~Free() { if (p != small) mem_free(p); } } free_p{p, small};
    memcpy(p, path, n + 1);
    while (n > 1 && p[n - 1] == '/') p[--n] = 0;
    // The leaf first: a directory already there, or one whose parent is, costs one call
    // (and the check below). Only past a missing parent is the path cut back, a level at a
    // time, and made again from there down: making every level from the root each time
    // was a dozen failed calls for every directory a tool asked for.
    usize end = n;
    i32 why = 0;
    while (!os_make_dir(p, &why)) {
        usize s = end;
        do --s; while (s > 0 && p[s] != '/');
        if (s == 0) { if (err) *err = why ? why : EIO; return false; } // nothing above it to make
        p[s] = 0;
        end = s;
    }
    while (end < n) {
        p[end] = '/';
        usize next = end + 1;
        while (next < n && p[next]) ++next;
        if (!os_make_dir(p, &why)) { if (err) *err = why ? why : EIO; return false; }
        end = next;
    }
    if (os_path_kind(path) == OsPathKind::Dir) return true;
    if (err) *err = ENOTDIR; // what was there may have been a file
    return false;
}

bool io_remove(const char* path, i32* err) {
    BlockingCall blocking("io_remove", path);
    { LocalPath tree_; if (io_tree_of(path, tree_)) { if (err) *err = EROFS; return false; } } // the tree is read, never written
    if (!path || !path[0]) { if (err) *err = ENOENT; return false; }
    i32 why = 0;
    if (os_remove(path, &why) || os_path_kind(path) == OsPathKind::None) return true;
    if (err) *err = why ? why : EIO;
    return false;
}

namespace {

struct RemoveNames { Array<char*> names; bool refused = false; };

void collect_entry(void* user, const char* name) {
    RemoveNames* l = (RemoveNames*)user;
    usize n = strlen(name);
    char* copy = l->refused ? nullptr : (char*)alloc_in(mem_general(), n + 1);
    if (!copy || !l->names.try_push(copy)) {
        if (copy) free_in(mem_general(), copy, n + 1);
        l->refused = true; // what was listed is still removed; the tree's own removal then fails
        return;
    }
    memcpy(copy, name, n + 1);
}

// Each entry is removed as it is (a file, a link, an empty directory); only one that will
// not go and is a directory is emptied first, so a link to a directory goes as a link and
// what it points at is never touched. `full` grows with the tree: a path is as long as the
// OS allows, as everywhere else in io.
bool remove_tree(Array<char>& full, u32 len, i32* why) {
    RemoveNames listing;
    Array<char*>& names = listing.names;
    i32 e = 0;
    bool ok = os_dir_each(full.data, collect_entry, &listing, &e);
    if (!ok && !*why) *why = e ? e : EIO;
    if (listing.refused) { ok = false; if (!*why) *why = ENOMEM; }
    for (char* name : names) {
        u32 n = (u32)strlen(name);
        full.len = len + 1; // what a growth keeps: the path so far and its NUL
        if (full.reserve(len + 2 + n)) {
            full.data[len] = '/';
            memcpy(full.data + len + 1, name, n + 1);
            e = 0;
            if (!os_remove(full.data, &e)) {
                if (os_path_kind(full.data) == OsPathKind::Dir) ok = remove_tree(full, len + 1 + n, why) && ok;
                else { ok = false; if (!*why) *why = e ? e : EIO; }
            }
            full.data[len] = 0;
        } else {
            ok = false;
            if (!*why) *why = ENOMEM;
        }
        free_in(mem_general(), name, n + 1);
    }
    names.free();
    e = 0;
    if (!os_remove_dir(full.data, &e)) { ok = false; if (!*why) *why = e ? e : EIO; } // emptied above: a directory
    return ok;
}

} // namespace

bool io_remove_tree(const char* path, i32* err) {
    BlockingCall blocking("io_remove_tree", path);
    { LocalPath tree_; if (io_tree_of(path, tree_)) { if (err) *err = EROFS; return false; } } // the tree is read, never written
    usize n = path ? strlen(path) : 0;
    if (!n) { if (err) *err = ENOENT; return false; }
    Array<char> full;
    if (n >= 0x7fffffff || !full.reserve((u32)n + 256)) { if (err) *err = ENOMEM; return false; }
    memcpy(full.data, path, n + 1);
    while (n > 1 && full.data[n - 1] == '/') full.data[--n] = 0;
    // Mostly a directory: an empty one, or nothing, goes in one call. Then a file or a
    // link, and only then a directory with something in it.
    i32 why = 0, first = 0;
    bool ok = os_remove_dir(full.data, &first) || os_remove(full.data) || os_path_kind(full.data) == OsPathKind::None ||
              (os_path_kind(full.data) == OsPathKind::Dir && remove_tree(full, (u32)n, &why));
    full.free();
    if (!ok && err) *err = why ? why : first ? first : EIO;
    return ok;
}

bool io_temp_dir(PathBuf& out, i32* err) { return os_temp_dir(out, err); }

bool io_make_temp_dir(const char* prefix, PathBuf& out, i32* err) {
    if (!prefix) { if (err) *err = EINVAL; return false; }
    return os_make_temp_dir(prefix, out, err);
}

bool IoQueue::cancel(Handle request) {
    if (!entries) return false;
    IoEntry* e = entries->get(request);
    if (!e || e->status != IoStatus::Pending) return false;
    if (e->provider) return io_providers_cancel(*this, request, *e); // completes as Cancelled at a later pump
    if (e->task) return io_tasks_cancel(*this, *e); // completes as Cancelled when a worker is done with it
    e->status = IoStatus::Cancelled; // queued: completes as Cancelled at the pump; in flight: when the ring answers
    if (!e->in_flight && os_handle_open(e->fd) && !e->fd_borrowed) { os_file_close(e->fd); e->fd = Handle{}; } // opened for sizing, never started
    return true;
}

namespace {

// The request's completion off the list it is on, into *out if given. False if it is not there.
bool remove_completion(IoQueue& q, Handle request, IoCompletion* out) {
    if (!q.entries) return false;
    IoEntry* e = q.entries->get(request);
    if (!e) return false;
    IoOwned* o = owned_of(q, e->owner);
    Array<IoCompletion>& list = o ? o->done : q.completed;
    for (u32 i = 0; i < list.len; ++i) {
        if (list[i].request != request) continue;
        if (out) *out = list[i];
        list[i] = list[list.len - 1]; // order among the rest does not matter
        --list.len;
        --q.unreaped;
        io_providers_entry_gone(q, request, *e);
        entry_free_path(*e);
        q.entries->destroy(request);
        return true;
    }
    return false;
}

} // namespace

bool IoQueue::take(Handle request, IoCompletion* out) {
    IoCompletion c;
    if (!remove_completion(*this, request, &c)) return false;
    if (out) *out = c;
    else { // nobody to own it
        if (c.bytes.data) c.bytes.free();
        if (io_is_stream(*this, c.made)) close(c.made);
    }
    return true;
}

bool IoQueue::reap(Handle request) { return remove_completion(*this, request, nullptr); }

bool IoQueue::is_pending(Handle request) const {
    if (!entries) return false;
    const IoEntry* e = entries->get(request);
    if (!e) return false;
    const IoOwned* o = owned_of(*this, e->owner);
    for (const IoCompletion& c : o ? o->done : completed) if (c.request == request) return false;
    return true;
}

Span<const IoCompletion> IoQueue::completions(const void* owner) const {
    if (!owner) return completed.span();
    const IoOwned* o = owned_of(*this, owner);
    return o ? o->done.span() : Span<const IoCompletion>{};
}

u32 IoQueue::pending(const void* owner) const {
    const IoOwned* o = owned_of(*this, owner);
    return o ? o->out : 0;
}

void IoQueue::drain(const void* owner) {
    if (!entries || !owner) return;
    // An owner that drains is going away: its streams close, and each provider closes what
    // it holds for it (a listener), whether or not a request of its is out.
    io_streams_close(*this, owner, false);
    io_providers_owner_gone(*this, owner);
    if (!owned_of(*this, owner)) return;
    // What has finished goes first, so every request of the owner's still alive is one that is out.
    for (IoOwned* o = owned_of(*this, owner); o->done.len;)
        if (!take(o->done[o->done.len - 1].request, nullptr)) { --o->done.len; --unreaped; } // no entry behind it: cannot be
    for (u32 i = 0; i < entries->len; ++i) {
        if (!entries->is_alive(i) || entries->items[i].owner != owner) continue;
        entries->items[i].dropped = true;
        cancel(entries->handle_at(i)); // queued: gone at the next pump; in flight or running: when it ends
    }
    f64 began = time_now();
    bool told = false;
    while (u32 out = pending(owner)) {
        pump();
        if (!pending(owner)) break;
        time_sleep(0.0002); // the disk's, or a task's worker's, to finish
        if (!told && time_now() - began > 5.0) {
            told = true;
            KV_WARN("io", "drain: still waiting for %u request(s) after 5 seconds (a task that does not look at ctl.cancelled()?)", out);
        }
    }
}

const char* IoQueue::backend_name() const { return io_ring_name(ring); }
Handle IoQueue::wake_handle() const { return io_ring_wake_handle(ring); }

namespace {

// The watched archives' files, looked at every kWatchEvery: one that changed is read again,
// its new table taken under the tree's lock (its old file kept for reads that borrow it), and
// one that is gone or no longer a usable zip is unmounted. Each is one IoMountChange.
void watch_mounts(IoQueue& q) {
    if (!q.mounts) return;
    f64 now = time_now();
    for (u32 i = q.mounts->len; i-- > 0;) {
        IoMount& m = (*q.mounts)[i];
        if (!m.watch || now < m.next_check) continue;
        m.next_check = now + kWatchEvery;
        OsStat st;
        bool there = os_path_stat(m.path.c_str(), &st) && st.kind == IoKind::File;
        if (there && st.mtime_ns == m.watched_mtime && st.size == m.watched_size) continue;
        IoMountChange ch;
        ch.at.set(m.at.c_str());
        IoMount fresh{};
        if (there && archive_open(fresh, q.mounts->allocator(), m.path.c_str(), 0, 0, m.prefix.empty() ? nullptr : m.prefix.c_str(), false, nullptr)) {
            TreeGuard g(&q);
            if (fd_borrowed(q, m.fd)) q.retired_fds.push(m.fd); else os_file_close(m.fd);
            pack_table_free(m.table, q.mounts->allocator());
            m.table = fresh.table;
            m.fd = fresh.fd;
            fresh.table = PackTable{};
            fresh.free_paths();
            m.watched_mtime = st.mtime_ns;
            m.watched_size = st.size;
            ++m.generation;
            KV_INFO("io", "mount %s: '%s' changed: read again (%u entries)", m.at.c_str(), m.path.c_str(), m.table.count);
        } else {
            KV_WARN("io", "mount %s: '%s' is %s: unmounted", m.at.c_str(), m.path.c_str(), there ? "no longer a usable zip" : "gone");
            LocalPath place;
            place.set(m.at.c_str());
            ch.gone = true;
            q.unmount(place.c_str());
        }
        q.changes.push(ch); // its path is the list's now
    }
}

} // namespace

void IoQueue::pump() {
    ++pumps;
    for (IoMountChange& ch : changes) ch.at.free();
    changes.clear();
    io_tasks_complete(*this);
    io_providers_pump(*this);
    close_retired(*this, false);
    watch_mounts(*this);
    bool capped = false;
    admit(*this, budget.bytes_per_pump, false, &capped);
    if (capped) ++pumps_capped;
}

usize IoQueue::pump_idle(usize bytes) {
    ++idle_calls;
    io_tasks_complete(*this);
    bool capped = false;
    f64 t0 = time_now();
    usize n = admit(*this, bytes ? bytes : 1, true, &capped);
    f64 dt = time_now() - t0;
    idle_bytes += n;
    if (n >= 4096) { // what admission cost per byte, smoothed; small calls say nothing useful
        f64 per_byte = dt / (f64)n;
        idle_seconds_per_byte = idle_seconds_per_byte == 0.0 ? per_byte : idle_seconds_per_byte * 0.7 + per_byte * 0.3;
    }
    return n;
}

usize IoQueue::idle_bytes_for(f64 seconds) const {
    usize most = budget.idle_bytes_per_call ? budget.idle_bytes_per_call : 1u << 20;
    if (seconds <= 0.0) return 0;
    if (idle_seconds_per_byte <= 0.0) return most > (1u << 20) ? 1u << 20 : most; // the first call: a modest guess
    f64 fit = seconds / idle_seconds_per_byte;
    usize bytes = fit >= (f64)most ? most : (usize)fit;
    return bytes < 16384 ? 16384 : bytes;
}

} // namespace kv

// ---- the process's tree (engine slice 16, KR58) ----------------------------------------------

namespace kv {

namespace {

// What the tree has at a path, copied out under the lock so it is read without it.
struct TreeHit {
    enum Kind : u8 { None, File, Entry, Dir } kind = None;
    i32         err = 0;     // for None: ENOENT, or EACCES (a held directory's link out of it)
    LocalPath   os;          // File: the file; Entry: the archive's file
    LocalPath   shown;       // Entry: "<archive>:<entry>", for logs
    u64         base = 0;    // Entry: where the archive starts in its file
    PackEntry   entry{};     // Entry: a copy
    i32         refused = 0; // Entry: why it cannot be read (ENOTSUP, EFBIG, EILSEQ), 0 if it can
};

// Whether `tree` (resolved, no trailing '/') is a directory of the tree: a mount's place or
// above one, a directory of a directory mount, or a prefix of a pack's names.
bool tree_is_dir(IoQueue& q, const char* tree) {
    usize tn = strlen(tree);
    LocalPath full, fold, name;
    for (u32 i = q.mounts->len; i-- > 0;) {
        IoMount& m = (*q.mounts)[i];
        const char* place = m.at.c_str();
        if (!strncmp(place, tree, tn) && (place[tn] == 0 || place[tn] == '/')) return true;
        const char* rel = under(tree, m.at);
        if (!rel) continue;
        if (!m.is_pack) {
            full.set(m.path.c_str(), m.path.len());
            full.append(rel);
            if (os_path_kind(full.c_str()) == OsPathKind::Dir) return true;
            continue;
        }
        // A pack: an entry whose name begins with the directory's, whatever its case.
        full.set(m.prefix.c_str(), m.prefix.len());
        full.append(rel);
        full.append('/');
        utf8_fold(full.c_str(), full.len(), fold);
        for (u32 k = 0; k < m.table.count; ++k) {
            const PackEntry& e = m.table.entries[k];
            if (e.name_len < fold.len()) continue;
            name.set(m.table.names + e.name_off, fold.len());
            LocalPath f;
            utf8_fold(name.c_str(), name.len(), f);
            if (!strcmp(f.c_str(), fold.c_str())) return true;
        }
    }
    return false;
}

// Under the lock: what is at `tree`.
void tree_hit(IoQueue& q, const char* tree, TreeHit& out) {
    out.kind = TreeHit::None; out.err = 0; out.os.clear(); out.shown.clear(); out.base = 0; out.entry = PackEntry{}; out.refused = 0;
    LocalPath full;
    PackEntry* pe = nullptr;
    i32 err = 0;
    i32 at = find_file(q, tree, full, &pe, &err);
    if (at >= 0) {
        IoMount& m = (*q.mounts)[(u32)at];
        if (!pe) { out.kind = TreeHit::File; out.os.set(full.c_str(), full.len()); return; }
        out.kind = TreeHit::Entry;
        out.os.set(m.path.c_str(), m.path.len());
        out.shown.set(full.c_str(), full.len());
        out.base = m.base;
        if (pe->flags & PackEntryUnsupported) out.refused = ENOTSUP;
        else if (io_entry_over_caps(m, *pe, full.c_str())) out.refused = EFBIG; // logged once, on the table's own entry
        else if (pe->method == ZipStored && pe->csize != pe->size) out.refused = EILSEQ;
        out.entry = *pe;
        return;
    }
    if (err == EACCES) { out.err = EACCES; return; }
    if (tree_is_dir(q, tree)) { out.kind = TreeHit::Dir; return; }
    out.err = ENOENT;
}

IoQueue* tree_queue() { return atomic_load(&g_tree, MO_ACQUIRE); }

// An entry's time, or its archive's where it has none (a .kpak's index keeps none).
i64 entry_time(const PackEntry& e, const OsStat& archive) { return e.mtime_ns ? e.mtime_ns : archive.mtime_ns; }

} // namespace

void io_tree_attach(IoQueue& q) {
    os_mutex_lock(&tree_mutex());
    atomic_store(&g_tree, &q, MO_RELEASE);
    os_mutex_unlock(&tree_mutex());
}

void io_tree_detach(IoQueue& q) {
    os_mutex_lock(&tree_mutex());
    if (atomic_load(&g_tree, MO_RELAXED) == &q) atomic_store(&g_tree, (IoQueue*)nullptr, MO_RELEASE);
    os_mutex_unlock(&tree_mutex());
}

bool io_tree_attached(const IoQueue& q) { return atomic_load(&g_tree, MO_ACQUIRE) == &q; }

bool io_tree_of(const char* path, PathBuf& tree) {
    if (!path || path[0] != '/' || !tree_queue()) return false;
    static const char* const tops[] = {"/assets", "/user"};
    bool in = false;
    for (const char* top : tops) {
        usize n = strlen(top);
        if (!strncmp(path, top, n) && (path[n] == 0 || path[n] == '/' || path[n] == '\\')) in = true;
    }
    if (!in) return false;
    if (path_resolve("/", path, tree) != PathError::None) { tree.clear(); tree.set(path); } // a bad path is the tree's, and fails there
    return true;
}

i32 io_tree_stat(const char* tree, IoStat* out) {
    *out = IoStat{};
    TreeHit hit;
    {
        IoQueue* q = tree_queue();
        if (!q) return ENOENT;
        TreeGuard g(q);
        tree_hit(*q, tree, hit);
    }
    switch (hit.kind) {
    case TreeHit::File: return io_stat_errno(hit.os.c_str(), out);
    case TreeHit::Dir: out->kind = IoKind::Dir; return 0;
    case TreeHit::Entry: {
        OsStat archive;
        if (!os_path_stat(hit.os.c_str(), &archive)) archive = OsStat{};
        out->kind = IoKind::File;
        out->size = hit.entry.size;
        out->mtime_ns = entry_time(hit.entry, archive);
        out->volume = archive.volume;
        return 0;
    }
    default: return hit.err == ENOENT ? 0 : hit.err; // nothing there: kind None, as a stat says it
    }
}

bool io_tree_read(const char* tree, IoBytes* out, Allocator* alloc, i32* err) {
    *out = IoBytes{};
    i32 unused = 0;
    if (!err) err = &unused;
    TreeHit hit;
    {
        IoQueue* q = tree_queue();
        if (!q) { *err = ENOENT; return false; }
        TreeGuard g(q);
        tree_hit(*q, tree, hit);
    }
    switch (hit.kind) {
    case TreeHit::File: return io_read_file(hit.os.c_str(), out, alloc, err); // an OS path: not the tree's
    case TreeHit::Dir: *err = EISDIR; return false;
    case TreeHit::None: *err = hit.err; return false;
    default: break;
    }
    if (hit.refused) { *err = hit.refused; return false; }
    // Opened again by its path: an unmount meanwhile closes nothing this read uses.
    IoMount m{};
    m.is_pack = true;
    m.base = hit.base;
    m.fd = os_file_open(hit.os.c_str(), false, err);
    if (!os_handle_open(m.fd)) return false;
    bool ok = read_entry_now(m, hit.entry, hit.shown.c_str(), out, alloc, err);
    os_file_close(m.fd);
    return ok;
}

namespace {

// One directory of the tree, merged: what each mount has there, the newest first, each name
// once whatever its case; then sorted bytewise.
struct TreeItem { u32 at; IoDirEntry e; };
struct TreeList {
    Array<char> text;
    Array<TreeItem> items;
    Map<u64, u32> by_fold; // a name's folded hash: its first item
    u32 flags = 0;
    bool add(const char* name, usize n, const IoStat& st) {
        if (!n) return false;
        if (name[0] == '.' && !(flags & IoListHidden)) return false;
        LocalPath own;
        own.set(name, n);
        u64 h = utf8_fold_hash(own.c_str());
        for (u64 k = h;; ++k) { // a hash two names share: the next slot
            const u32* got = by_fold.find(k);
            if (!got) { by_fold.set(k, items.len); break; }
            if (utf8_fold_equal(text.data + items[*got].at, own.c_str())) return false; // a newer mount has it
        }
        TreeItem it{text.len, IoDirEntry{}};
        memcpy(text.push_n(n + 1), own.c_str(), n + 1);
        it.e.st = st;
        it.e.hidden = name[0] == '.';
        it.e.utf8 = utf8_valid(own.c_str(), n);
        items.push(it);
        return true;
    }
    void free() { text.free(); items.free(); by_fold.free(); }
};

void tree_list_os(void* user, const OsDirEntry& oe) {
    TreeList& l = *(TreeList*)user;
    IoStat st = oe.st;
    l.add(oe.name, strlen(oe.name), st);
}

int tree_item_cmp(const void* a, const void* b, void* ctx) {
    const char* t = (const char*)ctx;
    return strcmp(t + ((const TreeItem*)a)->at, t + ((const TreeItem*)b)->at);
}

// Under the lock: every mount's part of `tree` into `l`. False when `tree` is no directory.
bool tree_gather(IoQueue& q, const char* tree, TreeList& l) {
    usize tn = strlen(tree);
    bool any = false;
    LocalPath full, fold, name, f;
    IoStat dir;
    dir.kind = IoKind::Dir;
    for (u32 i = q.mounts->len; i-- > 0;) {
        IoMount& m = (*q.mounts)[i];
        const char* place = m.at.c_str();
        // A mount whose place is below: the next of its place's names, a directory.
        if (!strncmp(place, tree, tn) && place[tn] == '/') {
            const char* rest = place + tn + 1;
            const char* slash = strchr(rest, '/');
            l.add(rest, slash ? (usize)(slash - rest) : strlen(rest), dir);
            any = true;
            continue;
        }
        const char* rel = !strcmp(place, tree) ? "" : under(tree, m.at);
        if (!rel) continue;
        if (!m.is_pack) {
            full.set(m.path.c_str(), m.path.len());
            full.append(rel);
            if (os_dir_list(full.c_str(), (l.flags & IoListSizes) != 0, tree_list_os, &l, nullptr)) any = true;
            continue;
        }
        OsStat archive;
        if (!os_path_stat(m.path.c_str(), &archive)) archive = OsStat{};
        full.set(m.prefix.c_str(), m.prefix.len());
        full.append(rel);
        if (full.len()) full.append('/');
        utf8_fold(full.c_str(), full.len(), fold);
        for (u32 k = 0; k < m.table.count; ++k) {
            const PackEntry& e = m.table.entries[k];
            const char* nm = m.table.names + e.name_off;
            if (e.name_len <= fold.len()) continue;
            if (fold.len()) {
                name.set(nm, fold.len());
                utf8_fold(name.c_str(), name.len(), f);
                if (strcmp(f.c_str(), fold.c_str()) != 0) continue;
            }
            any = true;
            const char* rest = nm + fold.len();
            const char* slash = strchr(rest, '/');
            if (slash) { l.add(rest, (usize)(slash - rest), dir); continue; } // a directory only its entries' names have
            IoStat st;
            st.kind = IoKind::File;
            st.size = e.size;
            st.mtime_ns = entry_time(e, archive);
            st.volume = archive.volume;
            l.add(rest, strlen(rest), st);
        }
    }
    return any || tree_is_dir(q, tree);
}

} // namespace

bool io_tree_list(const char* tree, u32 flags, bool (*fn)(void* user, const IoDirEntry& e), void* user, i32* err) {
    TreeList l;
    l.flags = flags;
    bool ok = false;
    i32 why = ENOENT;
    {
        IoQueue* q = tree_queue();
        if (q) {
            TreeGuard g(q);
            ok = tree_gather(*q, tree, l);
            if (!ok) {
                TreeHit hit;
                tree_hit(*q, tree, hit);
                why = hit.kind == TreeHit::File || hit.kind == TreeHit::Entry ? ENOTDIR : hit.err ? hit.err : ENOENT;
            }
        }
    }
    if (ok) { // the callbacks outside the lock: they may read the tree themselves
        if (l.items.len > 1) kv::sort(l.items.data, l.items.len, sizeof(TreeItem), tree_item_cmp, l.text.data);
        for (TreeItem& it : l.items) {
            it.e.name = l.text.data + it.at;
            if (!fn(user, it.e)) break;
        }
    } else if (err) {
        *err = why;
    }
    l.free();
    return ok;
}

namespace {

struct TreeWalk {
    bool (*fn)(void*, const char*, const IoStat&);
    void* user;
    LocalPath tree; // the directory being listed
    LocalPath rel;  // its path below the walk's root
    i32 count = 0;
    bool stop = false;
    Array<char> dirs; // this level's directories, NUL-ended, walked after its files
};

bool tree_walk_one(void* user, const IoDirEntry& e) {
    TreeWalk& w = *(TreeWalk*)user;
    usize n = strlen(e.name);
    if (e.st.kind == IoKind::Dir) { memcpy(w.dirs.push_n(n + 1), e.name, n + 1); return true; }
    if (e.st.kind != IoKind::File) return true;
    ++w.count;
    u32 base = w.rel.len();
    if (base) w.rel.append('/');
    w.rel.append(e.name, n);
    if (!w.fn(w.user, w.rel.c_str(), e.st)) w.stop = true;
    w.rel.truncate(base);
    return !w.stop;
}

bool tree_walk_dir(TreeWalk& w, i32* err) {
    Array<char> mine = w.dirs;
    w.dirs = Array<char>{};
    bool ok = io_tree_list(w.tree.c_str(), IoListSizes, tree_walk_one, &w, err);
    Array<char> sub = w.dirs;
    w.dirs = mine;
    for (u32 at = 0; ok && !w.stop && at < sub.len; at += (u32)strlen(sub.data + at) + 1) {
        const char* d = sub.data + at;
        u32 tl = w.tree.len(), rl = w.rel.len();
        w.tree.append('/');
        w.tree.append(d);
        if (rl) w.rel.append('/');
        w.rel.append(d);
        tree_walk_dir(w, nullptr);
        w.tree.truncate(tl);
        w.rel.truncate(rl);
    }
    sub.free();
    return ok;
}

} // namespace

i32 io_tree_walk(const char* tree, bool (*fn)(void* user, const char* relative, const IoStat& st), void* user, i32* err) {
    TreeWalk w;
    w.fn = fn;
    w.user = user;
    w.tree.set(tree);
    while (w.tree.len() > 1 && w.tree.c_str()[w.tree.len() - 1] == '/') w.tree.truncate(w.tree.len() - 1);
    bool ok = tree_walk_dir(w, err);
    w.dirs.free();
    return ok ? w.count : -1;
}

} // namespace kv
