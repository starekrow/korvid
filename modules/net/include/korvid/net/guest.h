// Korvid net: another module's work on the net thread (net slice 4, H14). HTTP has to run
// where the bytes are, and nothing else may: a guest is a pass of its own on the net
// thread, after the thread's connections are served, and holds connections there that
// the main thread never sees. Public, as tls_backend.h is, for the same reason: one module
// fills it (http), and a test can.
//
// A guest's connection is a connection as net_connect makes one (idna, the lookup, the
// race, TLS on the handshake thread, a stream with its two queues), and the guest is its
// holder, on the thread. Its calls are the queue's stream calls (io.h) by pointer.
//
// Every call here is the net thread's (the pump's, Inline), in the guest's own `pass`, but
// net_guest_add and net_guest_wake. A queue's guests are added before its first request.
#pragma once
#include "korvid/net/net.h"

namespace kv {

struct NetGuest {
    const char* name = "";                         // "http": logs
    void*       user = nullptr;
    void (*pass)(void* user, f64 now) = nullptr;   // once a pass of the thread's, after its connections are served
    f64  (*deadline)(void* user) = nullptr;        // the nearest time it has work at, or -1: the thread sleeps no longer
    // net_detach's (and IoQueue::free's), on the main thread once the net thread has
    // stopped: close every connection it holds (net_guest_close). Before net's own are freed.
    void (*stop)(void* user) = nullptr;
};
constexpr u32 kNetGuests = 4;
// The guest's id, from 1; 0 when net is not attached or has 4 already.
u32  net_guest_add(IoQueue& q, const NetGuest& g);
// The guest leaves: its pass is not run again (its connections are its to have closed).
// The main thread's; the pass under way, if any, ends first.
void net_guest_remove(IoQueue& q, u32 guest);
// The main thread: a pass soon, the net thread started if it has not been (a request the
// guest was given). Any other thread: net_guest_wake, a pass soon, once the main thread
// has started it.
void net_guest_start(IoQueue& q);
void net_guest_wake(IoQueue& q);

// A connection the guest holds. `req.owner`, `user` and `priority` are not read: the
// guest's, not a request's.
struct NetGuestConn;
struct IoStream;
// Null with a log line for no host or no port, or no memory for its TLS settings. A
// failure after the call is the connection's state.
NetGuestConn* net_guest_connect(IoQueue& q, u32 guest, const NetConnectRequest& req);
// 0 connecting; 1 up (the stream the guest's, below); -1 failed before it was up (*err).
i32  net_guest_state(const NetGuestConn* c, i32* err = nullptr);
// As IoQueue::read: bytes, 0 for none yet, -1 at the far end's end or a failure (net_guest_error).
i32  net_guest_read(NetGuestConn* c, void* buf, u32 cap);
// What has arrived as one run, not taken: valid until the guest's pass returns. Then take
// what was used; a read of 0 bytes says whether the end has come.
u32  net_guest_peek(NetGuestConn* c, const u8** data);
void net_guest_take(NetGuestConn* c, u32 n);
bool net_guest_write(NetGuestConn* c, const void* data, u32 size); // as IoQueue::write
u32  net_guest_room(NetGuestConn* c);
u32  net_guest_unsent(const NetGuestConn* c);
void net_guest_shut(NetGuestConn* c);
i32  net_guest_error(const NetGuestConn* c);                       // why the stream failed; 0 if it has not
// Closed: what is queued is sent (5 s at most), then the socket goes. A connect under way
// is dropped. The pointer is gone.
void net_guest_close(NetGuestConn* c);
// As net_conn_info, once up.
bool net_guest_info(const NetGuestConn* c, NetConnInfo* out);
// The connection let go of as an ordinary connection, up and open (a 101, a CONNECT's 2xx):
// its stream, with the guest's holder reference, for the main thread to adopt
// (io_stream_adopt, then io_stream_unhold). Null when it is not up. The pointer is gone
// either way; what it has not read stays in the stream for the next holder.
IoStream* net_guest_hand_over(NetGuestConn* c);

} // namespace kv
