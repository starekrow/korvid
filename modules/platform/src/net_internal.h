// Korvid platform: what each OS's sockets (posix/net_posix.cc, win32/net_win32.cc) give
// NetSocket::write_now (net_now.cc), so its waiting and its deadline are written once.
#pragma once
#include "korvid/platform/net.h"
#include "os_handle_table.h"

namespace kv {

enum class NetSend : u8 {
    Some,  // the kernel took *sent bytes (counted in bytes_out), maybe all
    Again, // it will take none now: wait until the socket can be written
    Over,  // the connection is over: `closed` and `error` are set
};
// One send of what the kernel will take now, without waiting. Loop's thread.
NetSend net_send_some(NetSocket& s, const u8* data, u32 size, u32* sent);
// Until the socket can be written, or `seconds` pass: a connect settled either way, room in
// the kernel's buffer, or an error for the next send to find.
void net_wait_writable(NetSocket& s, f64 seconds);
// Until one of `fds` (sockets or a listener's; those not open are passed over) has
// something to read, a connection to accept or its end, or `seconds` pass.
void net_wait_readable(const Handle* fds, u32 count, f64 seconds);

// ---- What each OS gives the listener and the connect (net_tcp.cc), which are written once.
// A socket is the OS's own value, -1 for none; an error is an errno on every OS.
// A TCP socket of `at`'s family bound to it and listening, non-blocking, not inherited; an
// IPv6 one hears IPv6 alone. *port is what it was bound to. -1 with *err.
i64  net_os_listen(const NetAddr& at, u16* port, i32* err);
// A connection waiting on a listener's socket, non-blocking and not inherited, with where it
// came from; -1 when there is none (anything but "none yet" is logged).
i64  net_os_accept(Handle listener, NetAddr* peer);
// A TCP socket of `to`'s family with a non-blocking connect to it begun. -1 with *err.
i64  net_os_connect(const NetAddr& to, i32* err);
void net_os_close(i64 socket);
// A socket's two ends, as far as the OS knows them yet; family None for what it does not
// (a Unix-domain socket, a connect not yet up).
void net_os_names(Handle fd, NetAddr* local, NetAddr* peer);
// shutdown(write) and TCP_NODELAY. False with *err.
bool net_os_shut_write(Handle fd, i32* err);
bool net_os_nodelay(Handle fd, bool on);
// What a watch of the socket reads (kOsQueued): whether it has output queued. After every
// change to `out`: write, flush, write_now.
inline void net_mark_queued(const NetSocket& s) { os_handle_set_flag(s.fd, kOsQueued, s.out.len != 0); }

// The index of the interface called `name` ("eth0"), or 0 when the machine has none of that
// name with an address: what a scope written by name means (net_addr_parse). Asked of
// net_interfaces.
u32 net_scope_index(const char* name);

// ---- The lookup (net_lookup.cc), over each OS's resolver.
// `host` is an ASCII name already checked, not a literal and not localhost. Fills *out with
// the OS's answer in its order (every address given `port`, duplicates dropped, `more` set
// past the room), waiting no longer than `seconds`. False with *err, one of Err's names.
bool net_os_lookup(const char* host, u16 port, NetFamily only, NetAddrs* out, f64 seconds, i32* err);
// Adds an address unless it is there already; sets `more` when there is no room.
void net_addrs_add(NetAddrs* out, const NetAddr& a);
// A test's own resolver in place of the OS's (POSIX: it runs on the helper thread, and may
// block as a resolver does); null for the OS's again. It returns 0 or one of Err's names.
using NetResolveFn = i32 (*)(const char* host, u16 port, NetFamily only, NetAddrs* out);
void net_lookup_seam(NetResolveFn fn);
// How many helpers are still out on a lookup their caller gave up on.
u32  net_lookups_left();

} // namespace kv
