// Korvid net: a guest's connections (guest.h). The connect is net_connect's (conn.cc, with
// the guest's record in place of a completion); once up, every call is the stream's
// holder's, by pointer (platform's io_stream_hold_*), on the net thread.
#include "net_internal.h"
#include <new>

namespace kv {

i32 net_guest_state(const NetGuestConn* c, i32* err) {
    if (err) *err = c->state < 0 ? c->err : 0;
    return c->state;
}

i32 net_guest_read(NetGuestConn* c, void* buf, u32 cap) { return c->state == 1 ? io_stream_hold_read(c->stream, buf, cap) : c->state < 0 ? -1 : 0; }

u32 net_guest_peek(NetGuestConn* c, const u8** data) {
    *data = nullptr;
    return c->state == 1 ? io_stream_hold_peek(c->stream, data) : 0;
}

void net_guest_take(NetGuestConn* c, u32 n) { if (c->state == 1) io_stream_hold_take(c->stream, n); }
bool net_guest_write(NetGuestConn* c, const void* data, u32 size) { return c->state == 1 && io_stream_hold_write(c->stream, data, size); }
u32  net_guest_room(NetGuestConn* c) { return c->state == 1 ? io_stream_hold_room(c->stream) : 0; }
u32  net_guest_unsent(const NetGuestConn* c) { return c->state == 1 ? io_stream_hold_unsent(c->stream) : 0; }
void net_guest_shut(NetGuestConn* c) { if (c->state == 1) io_stream_hold_shut(c->stream); }

i32 net_guest_error(const NetGuestConn* c) {
    if (c->state < 0) return c->err;
    return c->state == 1 ? io_stream_hold_error(c->stream) : 0;
}

bool net_guest_info(const NetGuestConn* c, NetConnInfo* out) {
    if (c->state != 1) { *out = NetConnInfo{}; return false; }
    *out = c->info;
    return true;
}

IoStream* net_guest_hand_over(NetGuestConn* c) {
    if (!c) return nullptr;
    if (c->state != 1) { net_guest_close(c); return nullptr; }
    IoStream* s = c->stream;
    if (c->conn) c->conn->gc = nullptr; // an ordinary connection from now on
    c->stream = nullptr;
    c->conn = nullptr;
    c->~NetGuestConn();
    mem_free(c);
    return s;
}

void net_guest_close(NetGuestConn* c) {
    if (!c) return;
    net_guest_conn_drop(*c->net, c);
    c->~NetGuestConn();
    mem_free(c);
}

} // namespace kv
