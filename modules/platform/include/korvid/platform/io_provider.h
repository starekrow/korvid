// Korvid platform: another module's requests on the I/O queue, and the backend's side of a
// stream (net slice 2, Q1 and Q2). What io_task.cc does from inside, a module does from
// outside: it adds a provider, begins a request for each thing it is asked, finishes it on
// a thread of its own, and completes it from the queue's pump. The caller cannot tell its
// requests from a file's or a task's: the same handle, the owner's list, take, reap,
// cancel and drain (io.h).
//
// A provider's requests have their own count. Adding one grows the queue's pool by its
// `requests`, which is all it may hold at once (completed and unreaped included): a burst
// of reads cannot refuse its request, nor a storm of its requests a read. The byte budget,
// max_in_flight's admission and the idle pump do not apply to them.
//
// Every call here is the main thread's (the queue's) but those marked as the backend's.
#pragma once
#include "korvid/platform/io.h"

namespace kv {

struct IoProvider {
    const char* name = "";                                       // "net": logs, a request's description
    void*       user = nullptr;
    u32         requests = 64;                                   // how many it may hold at once: the pool grows by this (4,096 at most)
    void (*pump)(void* user, IoQueue& q) = nullptr;              // each pump: io_provider_complete for what finished
    bool (*cancel)(void* user, Handle request) = nullptr;        // it completes Cancelled at a later pump; false: not one of its own
    void (*owner_gone)(void* user, const void* owner) = nullptr; // drain's: close what it holds for the owner
    void (*stop)(void* user) = nullptr;                          // io_provider_remove's and IoQueue::free's, before the pool goes
    void (*taken)(void* user, Handle request) = nullptr;         // a completion of its own reaped, taken, or dropped by a drain
};

constexpr u32 kIoProviders = 8;
constexpr u32 kIoProviderRequests = 4096; // the most one provider may hold

// The provider's id, from 1; 0 when there is no room (8 at most), its `requests` would
// pass what the queue reserved, or it has no pump.
u32    io_provider_add(IoQueue& q, const IoProvider& p);
// Stops it (`stop`), completes Cancelled whatever it still had out, and gives its room
// back. Its requests' completions already on lists stay there.
void   io_provider_remove(IoQueue& q, u32 provider);
// A request of the provider's, described by `what` (copied). Null handle with a log line
// when it holds `requests` already.
Handle io_provider_begin(IoQueue& q, u32 provider, const char* what, IoPriority priority, u64 user, const void* owner);
// Ends a request: onto its owner's list as a file's completion is. `c.request` is the
// handle begin gave; `user` and `owner` are filled from it. From the provider's `pump`.
// False for a handle that is not the provider's request still out.
bool   io_provider_complete(IoQueue& q, const IoCompletion& c);
// Wakes a loop asleep on the queue (set_wake's function), from any thread: a provider's
// thread calls it when something finished that the next pump should collect.
void   io_provider_wake(IoQueue& q);

// ---- A stream's backend -------------------------------------------------------------------
// A stream (io.h) is two byte queues, each with one writer and one reader and no lock: the
// holder writes `out` and reads `in` on the queue's thread; the backend fills `in` and
// drains `out` on its own. The backend makes the stream, its queues at 4 KiB (or their
// limits, if less) to grow as they fill, hands it to the holder through a completion
// (io_stream_adopt, then the completion's `made`), tends it as it serves it
// (io_stream_tend), and releases it once the holder has closed it, or at its stop. The
// memory goes with the last of the two.
//
// How a queue grows with nobody waiting (net slice 2, Decided 6). `in`: its writer, the
// backend, copies what is queued into a buffer twice the size and swaps it in; the holder's
// read counts itself in and out of a buffer (odd while in one), and a buffer swapped out
// is freed once that count shows no read can still be in it. `out`: its writer is the
// holder, which must not allocate, so the backend puts a bigger buffer on offer while the
// holder writes (or asks, by being refused), and a write that does not fit takes it,
// copies what is queued, and leaves the old one for the backend to free. In both, the
// positions do not move, so a reader in the old buffer finds the same bytes in either.
struct IoStream;

struct IoStreamOps {
    // The holder's thread: something for the backend to do. Bytes in an `out` that was
    // empty, room in an `in` the backend found full (io_stream_in_full), shut_write, close.
    // Not after the backend has released the stream, but it may run while the backend
    // releases it: touch nothing the backend frees after its release (the stream's `user`
    // included). Wake the backend; it learns which stream with io_stream_take_poke.
    void (*poke)(void* user, IoStream* s) = nullptr;
    // The holder's thread: the handle's description past "platform.stream#n:g ".
    int  (*describe)(void* user, const IoStream* s, char* out, u32 cap) = nullptr;
    // The holder's thread: a splice (io.h). The backend begins a request of its own and
    // returns it; null refuses. Both streams are its own and marked spliced already.
    Handle (*splice)(void* user, IoQueue& q, const IoSpliceRequest& req, IoStream* from, IoStream* to) = nullptr;
};

// What the holder has said, as io_stream_holder gives it.
constexpr u32 kIoStreamShut   = 1; // shut_write: send what is queued, then the end
constexpr u32 kIoStreamClosed = 2; // close: send what is queued (the backend's time), then close

// The backend's thread. A stream with its queues at their start, 4 KiB at most each, to grow
// to the limits; null without memory.
// `user` is the backend's for this stream (io_stream_user).
IoStream* io_stream_make(u32 in_limit, u32 out_limit, const IoStreamOps* ops, void* ops_user, void* user);
void*     io_stream_user(const IoStream* s);
// The backend's, each time it serves the stream and is not between a peek and its
// consume: the buffers the two sides swapped out as their queues grew, freed once no
// reader can be in them, and a bigger outbound buffer put on offer while the holder writes
// (io.h, Decided 6). A backend that never calls it gets no growth past the start of `out`.
void      io_stream_tend(IoStream* s);
// Whether a stream is one a backend made with these ops: its own, for a call about it.
bool      io_stream_is(const IoStream* s, const IoStreamOps* ops);
// The backend's thread. Its `in`: how much more it takes; bytes copied in (no more than
// room), *was_empty set when the holder had nothing waiting before them (wake it).
u32       io_stream_in_room(const IoStream* s);
u32       io_stream_fill(IoStream* s, const void* data, u32 size, bool* was_empty = nullptr);
// The backend's thread: room in `in` as one run (a receive straight into the ring: call
// again after committing, for the run past the wrap), and the bytes put there committed.
u32       io_stream_in_span(IoStream* s, u8** data);
void      io_stream_in_commit(IoStream* s, u32 n, bool* was_empty = nullptr);
// The backend's thread: `in` is full and the backend stops filling it. True while it is
// still full: the holder's next read that makes room pokes. False: room came meanwhile.
bool      io_stream_in_full(IoStream* s);
// The backend's thread. Its `out`: bytes queued, the first run of them (contiguous: call
// again after consuming), and the bytes it has taken.
u32       io_stream_out_queued(const IoStream* s);
u32       io_stream_out_peek(const IoStream* s, const u8** data);
// The backend's thread: `out` is empty and the backend waits for bytes. True while it is
// still empty: the holder's next write pokes. False: bytes came meanwhile.
bool      io_stream_out_idle(IoStream* s);
void      io_stream_out_consume(IoStream* s, u32 n);
// The backend's thread. The far end's end, in order: read gives -1 once `in` is empty.
// A failure: read gives -1 at once, write false, and the error is the stream's.
void      io_stream_end(IoStream* s);
// The backend's thread: whether the holder has poked this stream since the last take.
bool      io_stream_take_poke(IoStream* s);
void      io_stream_fail(IoStream* s, i32 err);
// A failure in order (net slice 3: TLS's errors after good bytes, a cut with no close):
// read gives what is queued, then -1; write is refused at once; the error is the stream's.
void      io_stream_fail_in_order(IoStream* s, i32 err);
// Any thread: what the holder has said (kIoStreamShut, kIoStreamClosed).
u32       io_stream_holder(const IoStream* s);
// The backend's: its part is over. The stream is freed now if the holder has closed it,
// else when the holder does; the holder's calls see it failed (ECANCELED unless it had
// failed or ended already) and poke no more. On the backend's thread once the holder has
// closed; on the holder's thread at any time (a stop).
void      io_stream_release(IoStream* s);

// The backend's thread, while a splice runs: what `from` holds unread moved into `to`'s
// outbound queue, as much as fits (the bytes moved); and the end of it, the holder's read
// and write its own again. `backend_shut` says the holder's shut_write for it (shut_after).
u32       io_stream_splice_move(IoStream* from, IoStream* to);
u32       io_stream_in_queued(const IoStream* s); // what the holder has not read: the splice's to move
void      io_stream_splice_end(IoStream* from, IoStream* to);
void      io_stream_backend_shut(IoStream* s);

// ---- A holder with no handle ----------------------------------------------------------------
// The holder's calls by pointer, for a holder that is not the queue's: another module's
// work on the backend's own thread (net's guests, net slice 4). The same rules as the
// queue's calls (io.h), on whichever one thread holds the stream. io_stream_hold takes the
// holder's reference, as io_stream_adopt does; io_stream_hold_close gives it back.
void io_stream_hold(IoStream* s);
i32  io_stream_hold_read(IoStream* s, void* buf, u32 cap);  // as IoQueue::read: -1 at the end or a failure
// The first run of what has arrived, not taken: valid until the backend next serves the
// stream (on the holder's own thread: until it returns to the backend). Then take what was used.
u32  io_stream_hold_peek(IoStream* s, const u8** data);
void io_stream_hold_take(IoStream* s, u32 n);
bool io_stream_hold_write(IoStream* s, const void* data, u32 size);
u32  io_stream_hold_room(IoStream* s);
u32  io_stream_hold_unsent(const IoStream* s);
void io_stream_hold_shut(IoStream* s);
void io_stream_hold_close(IoStream* s);
// The reference io_stream_hold took, given back with no close: the stream goes on with its
// other holder, a handle io_stream_adopt made for it (a guest's connection handed over).
void io_stream_unhold(IoStream* s);
i32  io_stream_hold_error(const IoStream* s); // the failure's, once it has failed; 0 otherwise

// A lend (net slice 4, Decided 15): a stream the queue's holder has, held for a while by
// another thread by the calls above (an HTTP request's body or sink, on the net thread).
// The ways lent are the borrower's: the handle's read says 0 (kIoLendRead), its write
// false, room 0 and shut_write nothing (kIoLendWrite). stream_info still answers; close
// still closes, and the borrower sees kIoStreamClosed and is woken. A stream lent already,
// or in a splice the same way, is refused (null), as a splice of a lent stream is.
// The lend has a reference of its own until io_stream_lend_end, the borrower's, which gives
// the ways back. While the stream is lent, `wake` is called from the backend's thread
// whenever it fills `in`, takes from `out`, ends or fails (platform's calls make it, beside
// whatever the backend wakes itself), and at the handle's close: it and
// `wake_user` must stay callable as long as the queue lives (a backend's call can be under
// way as the lend ends), and should be cheap.
constexpr u32 kIoLendRead  = 1;
constexpr u32 kIoLendWrite = 2;
IoStream* io_stream_lend(IoQueue& q, Handle stream, u32 ways, void (*wake)(void*), void* wake_user);
void      io_stream_lend_end(IoStream* s);

// The main thread, from a provider's pump: the handle for a stream the backend made, the
// holder's from now on (its completion's `made`). The owner's: drain closes it.
Handle    io_stream_adopt(IoQueue& q, IoStream* s, const void* owner);
// The stream behind a handle the holder still has, or null: for a provider's own calls
// about it (net_conn_info).
IoStream* io_stream_of(IoQueue& q, Handle stream);

} // namespace kv
