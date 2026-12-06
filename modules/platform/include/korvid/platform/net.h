// Korvid platform: TCP. A listener accepts; a socket reads what has arrived and queues what
// is to be sent, draining it when the pump flushes. None of that blocks, and nothing spawns
// a thread: whoever owns a socket polls it once per frame. For straight-line code (a
// tool_task) each has a twin that waits, given a time: accept(seconds), read(buf, cap,
// seconds), write_now, net_connect_now. The CLI's transport, and a game's if it wants one.
// Loopback by default, 127.0.0.1 and ::1; a listener may open to every interface, and
// should think before it does.
//
// IPv4 and IPv6 are one thing here (net slice 1): an address is a NetAddr of either family,
// and a listener opened by port hears both, on a socket for each. Every IPv6 socket the
// engine makes hears IPv6 alone (IPV6_V6ONLY), since the OSes disagree about what one
// would hear otherwise, so a peer's address is never an IPv4 one dressed as IPv6.
//
// A socket or listener used after it is over or closed (a write to a connection gone, a
// read after close(), an accept on a listener whose open failed) says false, 0 or -1 as
// below, and a dev or debug build also logs a warning, once per socket, naming what
// happened: code that does not check gets told rather than spinning in silence.
#pragma once
#include "korvid/core/array.h"
#include "korvid/platform/os_handle.h"

namespace kv {

// ---- Addresses (net slice 1, N1) --------------------------------------------------------
// An IPv4 or IPv6 address with its port: plain data, 24 bytes, no pointer, so it is copied,
// compared and kept like a number. The one type for both families everywhere an address is
// taken or handed back.
//
//   NetAddr a;
//   if (!net_addr_parse("[fe80::1%eth0]:7000", &a)) ...   // or "10.0.0.2", with default_port
//   char text[kNetAddrText]; net_addr_format(a, text, sizeof text);   // "[fe80::1%2]:7000"
//
// An IPv4 address carried inside an IPv6 one (::ffff:1.2.3.4) is never a NetAddr: it parses
// as V4 1.2.3.4, and a peer that arrives that way is handed up as V4.
enum class NetFamily : u8 { None, V4, V6 };

struct NetAddr {
    NetFamily family = NetFamily::None;
    u16       port   = 0;  // host order
    u32       scope  = 0;  // an interface's index, for a link-local IPv6 address; else 0
    u8        ip[16] = {}; // V4: the first 4 bytes. Network order

    bool is_loopback() const;   // 127.0.0.0/8, ::1
    bool is_any() const;        // 0.0.0.0, ::
    bool is_link_local() const; // 169.254.0.0/16, fe80::/10: an IPv6 one needs a scope to be reached
    bool is_multicast() const;  // 224.0.0.0/4, ff00::/8
};

// The bytes that hold any address net_addr_format writes, its NUL included.
constexpr u32 kNetAddrText = 64;

// Reads an address: `127.0.0.1`, `127.0.0.1:80`, `::1`, `[::1]`, `[::1]:80`, `fe80::1%eth0`,
// `[fe80::1%3]:80`, and an IPv6 address whose last part is dotted (`::ffff:1.2.3.4`, which
// is V4). A scope is an interface's name or its index; a name is asked of the OS here, once,
// and one the machine does not have is refused. Without a port in the text, the port is
// `default_port`.
//
// False, with *out cleared, for anything else: an empty string, a host name, the short and
// hex forms inet_aton takes (`1.2.3`, `0x7f.1`), a leading zero in a dotted part or a port
// (octal to some parsers), a port past 65,535, a bare IPv6 address followed by `:port`
// (brackets say where the address ends), a scope on an IPv4 address, anything after the
// end. The engine's own parser, so the answer is the same on every OS.
bool net_addr_parse(const char* text, NetAddr* out, u16 default_port = 0);
// Writes the one form the engine uses (RFC 5952): lower case, the longest run of zero groups
// folded once, a scope as its index (`fe80::1%3`), and with a port `1.2.3.4:80` or
// `[::1]:80`. Two addresses that are equal print the same. No address at all is "none".
// Always NUL-ended; kNetAddrText bytes hold any.
void net_addr_format(const NetAddr& a, char* out, u32 cap, bool with_port = true);
// The same family, address and scope, and the same port unless told not to look.
bool net_addr_equal(const NetAddr& a, const NetAddr& b, bool with_port = true);
// 127.0.0.1 or ::1, and 0.0.0.0 or ::, at a port.
NetAddr net_addr_loopback(NetFamily f, u16 port);
NetAddr net_addr_any(NetFamily f, u16 port);

// Who may connect to a listener: this machine only, or anyone who can reach it.
enum class NetScope : u8 { Loopback, Any };

// A family as a bit, in NetListener's `families` and `skip`.
constexpr u8 kNetV4 = 1;
constexpr u8 kNetV6 = 2;

struct NetListener {
    Handle fds[2];       // OsKind::Socket: the IPv4 socket, the IPv6 one. Either may be null
    u16   port = 0;      // the bound port, one for both; what the OS chose when asked for 0
    u8    families = 0;  // what is open: kNetV4, kNetV6, or both
    u8    skip = 0;      // families open(port, scope) leaves out, as on a machine without them: an IPv4-only listener, a test's
    u32   backlog = 8;   // connections the OS holds before they are accepted; set before open (net slice 2)
    u8    turn = 0;      // which socket accept() asks first next time
    i32   error = 0;     // why the last open failed, as an errno (EADDRINUSE); 0 once one succeeds
    bool  warned = false; // a dev or debug build has warned of its use while not open

    // Listens on both families at one port: 127.0.0.1 and ::1, or with NetScope::Any
    // 0.0.0.0 and ::. Asked for port 0, the OS picks one that both can have.
    //
    // A family the machine does not have is not a failure: with IPv6 turned off it opens
    // with IPv4 alone, `families` says so, and one info line in the log says which is
    // missing and why. False (*err and `error`: EADDRINUSE, EACCES, the OS's errno) if
    // neither can listen, or if either is refused for any other reason: a port taken in
    // one family is a port taken. A failure is not logged: it is the caller's to report
    // (os_error_text). A port in use is EADDRINUSE on every OS (Windows' exclusive-use
    // bind included).
    bool open(u16 port, NetScope scope = NetScope::Loopback, i32* err = nullptr);
    // Listens at exactly this address: one socket, of its family. Port 0: the OS picks.
    bool open(const NetAddr& at, i32* err = nullptr);
    void close();
    bool is_open() const { return os_handle_open(fds[0]) || os_handle_open(fds[1]); }
    // A connected socket, or none (not is_open) when nobody is waiting. Non-blocking. The
    // two sockets are asked in turn, the other one first each time, so neither family
    // waits on the other. On a listener that is not open, none, and a dev or debug
    // build's warning saying why (its open's error): a loop waiting on it would wait for
    // ever.
    Handle accept();
    // The same, and who it is: *peer is the address the connection came from (also the
    // socket's `peer` once adopted).
    Handle accept(NetAddr* peer);
    // The same, waiting up to `seconds` for one (less than 0: as long as it takes): for
    // straight-line code, which waits here instead of looping on accept() with a sleep. The
    // null handle when the time ran out. On a listener that is not open, the null handle
    // too, after the time (a dev or debug build warns): a loop of these waits, not spins.
    Handle accept(f64 seconds);
};

// Where a socket's connection stands. One that was accepted is Up from the start; one
// that net_connect_local made is Connecting until the OS says which way it went.
enum class NetLink : u8 { None, Connecting, Up, Failed };

struct NetSocket {
    Handle   fd;       // OsKind::Socket
    Array<u8> out;        // queued for sending; flush() drains what the kernel takes. Set out.alloc before the first write to say where it lives
    u32       out_limit = 64 * 1024; // past this, writes are dropped and counted, never blocked on
    bool      closed = false;        // over, both ways: a send or a read failed, the connect failed, or the peer's end was read and shut_write said this one's
    bool      ended = false;         // read has seen the peer's end, in order: no more will come. Writes go on (the answer to a half-close) until close() or shut_write()
    NetLink   link_state = NetLink::None; // what link() last found
    i32       error = 0;             // why it is closed, as an errno: ECONNREFUSED, ECONNRESET; 0 for a peer that closed in order
    u64       bytes_in = 0, bytes_out = 0, dropped = 0; // read; taken by the kernel (flush, write_now); refused by write past out_limit
    bool      warned = false;        // a dev or debug build has warned of its use after it was over or closed
    bool      shut = false;          // shut_write() has told the peer no more is coming
    NetAddr   peer, local;           // the far end and this one, from adopt or the connect; family None for a Unix-domain socket

    // Takes ownership of a socket (from accept) and makes it non-blocking.
    void adopt(Handle fd);
    bool is_open() const { return os_handle_open(fd) && !closed; }
    // Where the connection stands. Free for a socket that is Up or over; while Connecting it
    // asks the OS, without waiting, and remembers the answer. Failed is also `closed`, with
    // `error` saying why (ECONNREFUSED: nobody is listening there). read() asks this
    // itself, so a caller that only reads sees a refused connection as -1 with the error
    // set, never as an empty stream.
    NetLink link();
    // Bytes read into buf, 0 when nothing has arrived, -1 when no more will come: the peer's
    // end, in order (`ended`, `error` 0), or the connection lost (`closed`, `error` saying
    // why). After the peer's end the socket still sends: a peer that only half-closed is
    // waiting for the answer, and write, flush, write_now and shut_write work as before, so
    // is_open() stays true. Code with nothing to answer calls close() at -1; code that keeps
    // a connection by a flag keeps it while `is_open() && !ended`. After close() (or on a socket never adopted) it is 0,
    // as if nothing had arrived yet, and a dev or debug build warns.
    i32  read(void* buf, u32 cap);
    // The same, waiting up to `seconds` (less than 0: as long as it takes) for bytes or the
    // end: 0 then means the time ran out with nothing arrived. A connect still under way is
    // waited out first. For straight-line code, which waits here instead of looping on
    // read() with a sleep. On a socket not open (after close()), 0 after the time, as above.
    i32  read(void* buf, u32 cap, f64 seconds);
    // Queues bytes; false if the queue would pass out_limit (then nothing is queued), and
    // false for good once the socket is over or closed: a loop that retries until write
    // takes its bytes must also stop when is_open() turns false, or it never ends (a dev or
    // debug build warns at the first such write). write_now is that loop, done right.
    bool write(const void* data, u32 size);
    bool write_str(const char* s);
    // Sends `data` now, after whatever is still queued, waiting while the kernel will take
    // no more: true once the kernel has all of it, false if the connection is over, with
    // `error` saying why (or was over before the call: then a dev or debug build warns).
    // Nothing is dropped and out_limit does not apply; nothing is left for flush(). It
    // blocks the calling thread while the peer is not reading, and waits out a connect
    // still under way. For a tool that does one thing at a time; code that must not block
    // uses write, room() and flush.
    //
    // With `seconds` 0 or more it waits no longer than that, and false may also mean the
    // time ran out: then is_open() is still true, and what the kernel had not taken is
    // queued in `out` (past out_limit if need be), so a later write_now or flush goes on
    // where this one stopped. 0 sends what the kernel takes now and queues the rest. So:
    //     if (!s.write_now(buf, n, 5.0)) { if (s.is_open()) /* a peer not reading */; else /* gone: s.error */; }
    bool write_now(const void* data, u32 size, f64 seconds = -1.0);
    // Backpressure, for a caller that would rather hold its data than have write drop it:
    // what is queued and not yet sent, and how much more write will take. Two reads of
    // fields: nothing is asked of the OS.
    u32  pending() const { return out.len; }
    u32  room() const { return out.len < out_limit ? out_limit - out.len : 0; }
    // Sends what the kernel will take now, without waiting: what it will not take stays
    // queued for the next flush.
    void flush();
    // Half-close: sends what is queued, waiting as write_now does and no longer than
    // `seconds`, then tells the peer no more is coming. Reads go on: what the peer sends
    // after still arrives, until its own end. A write after it is refused, as one after
    // close() is. False if the connection is over, or the time ran out with bytes still
    // queued: then nothing was said to the peer, and the call may be made again. It waits
    // only when something is queued or a connect is still under way.
    //
    // The peer reads the end as any end, -1 with no error, and may go on sending: its
    // answer, then its own shut_write or close(). Once both ends have said it (this call
    // after read saw the peer's end, or the other way round) the connection is over:
    // `closed`, with `error` 0.
    bool shut_write(f64 seconds = -1.0);
    // TCP_NODELAY, which adopt turns on: the engine queues and flushes whole writes, and
    // the OS's own delay on top only adds 40 ms to a line protocol. False turns the OS's
    // delay back on, for a socket that sends many small pieces it does not gather itself.
    bool set_nodelay(bool on);
    // Closes the socket and gives the queue's memory back: nothing else to free. What was
    // still pending() is not sent: flush until it is 0 first, to send everything.
    void close();
    // The same, with a reset (SO_LINGER 0): the peer reads ECONNRESET, not an end in order.
    // For a test's peer, and for what must stop a connection now.
    void close_reset();
    // One send of what the kernel takes now, past anything queued in `out` (which it does
    // not touch), without waiting: the bytes taken, 0 when it will take none now (or a
    // connect is still under way), -1 when the connection is over (`closed`, `error`). For
    // a thread that keeps its own queue and waits on many sockets (net slice 2).
    i32  send_some(const void* data, u32 size);

    // A Unix-domain socket's (KR49, below): read() that also takes the descriptors sent
    // with the bytes, each made a handle of this process's (a socket, a pipe, or anything
    // else as a file), close-on-exec. *got says how many went into `handles`; any past
    // `handle_cap` are closed and counted in handles_dropped. The caller owns those it got.
    i32  read_with(void* buf, u32 cap, Handle* handles, u32 handle_cap, u32* got);
    // write_now, with descriptors sent alongside the first byte of `data` (size at least 1;
    // at most kNetMaxHandles of them, each an open handle: the peer gets its own copy, and
    // the caller keeps its). What was queued goes first. False as write_now, or with
    // `error` EINVAL for a handle that is not open, too many, or no bytes to carry them.
    bool write_now_with(const void* data, u32 size, const Handle* handles, u32 count, f64 seconds = -1.0);
    u64  handles_dropped = 0; // received past what read_with was given room for, and closed
};

// Non-blocking connect to an address of either family. The socket is usable at once:
// writes queue, and flush() sends once the connection is up; link() says when it is, or
// that it was refused. False (*err) when no socket could be made or the OS refuses the
// address outright (no route to it, no such family here), and with Err::Invalid for no
// address at all or a link-local IPv6 address with no scope: every OS fails that connect,
// each with another error, so it is refused here, with a log line saying a scope is needed.
// A refusal by the peer comes at once on POSIX; on Windows the OS retries the connect
// first, and a port nobody listens on is Failed (ECONNREFUSED) about 2 seconds later.
// Nothing else here logs: a failure is the caller's to report, with err.
bool net_connect(const NetAddr& to, NetSocket* out, i32* err = nullptr);
// The same, waiting up to `seconds` (less than 0: as long as it takes) for the connect to
// go one way or the other: true once it is Up; false, with *err and the socket's `error`
// saying why (ECONNREFUSED: nobody listens there; ETIMEDOUT: the time ran out, which is
// how an address that drops packets ends: left to itself the OS waits minutes), and the
// socket closed. A refusal is an answer here, where a read would see it only as an end.
// On Windows a refusal takes about 2 seconds to come (above). For straight-line code.
bool net_connect_now(const NetAddr& to, NetSocket* out, f64 seconds, i32* err = nullptr);
// The two above, to 127.0.0.1:port. For tools and tests.
bool net_connect_local(u16 port, NetSocket* out, i32* err = nullptr);
bool net_connect_local_now(u16 port, NetSocket* out, f64 seconds, i32* err = nullptr);

// Closes a socket nobody adopted (one accept returned that is being turned away).
void net_close(Handle fd);

// ---- Datagrams (net slice 1, N7) ----------------------------------------------------------
// UDP: what a game's own netcode is written on, and how one finds another on a LAN. Bound
// to a port on both families, as a listener is, or to exactly one address. Nothing waits
// and nothing queues: a datagram the kernel will not take now is dropped and counted, since
// a datagram late is a datagram wrong and its sender already lives with loss.
//
//   NetDatagram d; d.open(7000, NetScope::Any);
//   d.send_to(peer, packet, size);
//   u8 buf[kNetDatagramSafe]; u32 n; NetAddr from;
//   while (d.recv_from(buf, sizeof buf, &n, &from)) ...      // each tick, until none is waiting
//
// Watched like a socket (PlatformWatch::add, platform_watch_add), and either handle is an
// Alertable's source. No connected UDP, no batched sends, no path-MTU discovery.
struct NetDatagram {
    Handle fds[2];       // OsKind::Socket: the IPv4 socket, the IPv6 one, as a listener's
    u16    port = 0;     // the bound port, one for both
    u8     families = 0; // what is open: kNetV4, kNetV6, or both
    u8     skip = 0;     // families open(port, scope) leaves out, as a listener's
    bool   shared = false; // set before open: other sockets that say so too may hold the same port (below)
    u8     turn = 0;     // which socket recv_from asks first next time
    bool   warned = false; // the log has said, once, that a send had no socket of its family
    i32    error = 0;    // why the last open or send failed, as an errno; 0 once one succeeds
    u64    sent = 0, received = 0; // datagrams each way
    u64    dropped = 0;   // sends the kernel would not take now
    u64    truncated = 0; // received larger than the buffer given, and cut to it
    u64    refused = 0;   // refusals heard from a port nobody holds (the OS's report of one; never an error)

    // As NetListener::open: both families at one port (0: the OS picks one both can have), a
    // family the machine lacks not a failure, or exactly one address.
    bool open(u16 port, NetScope scope = NetScope::Loopback, i32* err = nullptr);
    bool open(const NetAddr& at, i32* err = nullptr);
    void close();
    bool is_open() const { return os_handle_open(fds[0]) || os_handle_open(fds[1]); }
    // A port held by one socket is taken (Err::AddrInUse), unless every socket at it set
    // `shared` before its open: then each opens, in this program or another. It is for
    // discovery, where two copies of a game on one machine must both hear the port:
    //     NetDatagram d; d.shared = true; d.open(7000, NetScope::Any); d.join(group, index);
    // - A datagram sent to a group the sockets joined, or broadcast, reaches each of them.
    // - A datagram sent to the port by address reaches one of them, and which is the OS's
    //   choice (by the sender on Linux, the last to open elsewhere). So an answer goes to
    //   the asker's address and a port of its own (a second socket, open(0)), never to the
    //   shared port.
    // - A socket that did not ask shares with nobody: its port stays its own, and one that
    //   asks for it is refused as any other is.
    // - Any program on the machine that asks may share, another user's too: nothing sent
    //   to a shared port is private, which a discovery port is not anyway.

    // Sends one datagram, from the socket of `to`'s family. False when it was not sent:
    // the kernel would take none now (`dropped` counts it), the socket has no such family
    // (`error` Err::NotSupported, logged once), or the OS refused it (`error`: no route,
    // too large for the link, a broadcast not asked for). Never blocks. A send to a port
    // nobody holds succeeds, and never breaks the socket on any OS.
    bool send_to(const NetAddr& to, const void* data, u32 size);
    // The next datagram waiting, from either family in turn: true with its bytes in `buf`,
    // *size of them, and who sent it. False when none is waiting. The size is apart from
    // the answer because an empty datagram is a datagram. One larger than `cap` is cut to
    // `cap` and counted in `truncated`: never an error.
    bool recv_from(void* buf, u32 cap, u32* size, NetAddr* from);
    // The same, waiting up to `seconds` (less than 0: as long as it takes) for one.
    bool recv_from(void* buf, u32 cap, u32* size, NetAddr* from, f64 seconds);

    // Options, off until asked for. Each false if the OS refuses, or no socket here is of
    // the family it is about.
    // Lets send_to reach a broadcast address (255.255.255.255, a NetInterface's
    // `broadcast`). IPv4: IPv6 has none, and uses a multicast group.
    bool set_broadcast(bool on);
    // Joins or leaves a multicast group of either family, on an interface by its index
    // (NetInterface::index; 0: the OS's choice). Datagrams sent to the group at this
    // socket's port then arrive here.
    bool join(const NetAddr& group, u32 interface_index = 0);
    bool leave(const NetAddr& group, u32 interface_index = 0);
    // What this socket's own sends to a group do: how many hops they live (1: this link
    // only), whether this machine hears them too (`loop_back`: what two programs on one
    // machine need to find each other), and the interface they leave by (0: the OS's
    // choice, by its routes).
    bool set_multicast(u8 hops, bool loop_back, u32 interface_index = 0);
};
// A payload that crosses the internet unfragmented, with room for a tunnel's header.
constexpr u32 kNetDatagramSafe = 1200;

// ---- Names (net slice 1, N5) -------------------------------------------------------------
// A host name's addresses, with a deadline that is kept. The OS's lookup blocks for as long
// as its resolver likes and cannot be stopped; this one costs the caller `seconds` and no
// more (less than 0: as long as it takes).
//
//   NetAddrs found; i32 err = 0;
//   if (!net_lookup_now("example.com", 443, &found, 5.0, NetFamily::None, &err)) ... os_error_text(err)
//   for (u32 i = 0; i < found.count; ++i) if (net_connect_now(found.at[i], &sock, 5.0)) break;
//
// - A literal address is parsed, not looked up, and `localhost` (and any name ending
//   `.localhost`) is 127.0.0.1 and ::1 without asking anyone: a machine with no resolver,
//   or a wrong hosts file, still reaches itself.
// - The name is ASCII, as DNS holds it: letters, digits, hyphens and dots, 253 bytes at
//   most. Anything else is Err::Invalid, with a log line naming the host and
//   idna_from_utf8 (the idna module), which turns a name as people write it into this.
//   So is a name whose last part is a number (`1.2.3`): an address written wrongly,
//   which some resolvers would take as one nobody meant.
// - The order is the OS's: it sorts by RFC 6724 and knows the machine's routes. Duplicates
//   are dropped, and a family the machine has no address of is not asked for.
// - False, with *err: Err::NoName (no such host, or no address of the family asked for),
//   Err::Again (the resolver could not answer now), Err::TimedOut, Err::Busy, Err::Invalid.
//
// On POSIX the lookup runs on a helper thread the caller waits on; at the deadline the
// helper is left to finish and free what it holds. At most kNetLookupsLeft may be left
// behind at once: the next lookup fails at once with Err::Busy and a log line, since a
// resolver that has stopped answering should not be given a thread per call. Windows'
// lookup can be cancelled, and is.
//
// A blocking call: a dev or debug build warns when a paced loop's system makes it.
struct NetAddrs {
    NetAddr at[16];
    u32     count = 0;
    bool    more  = false; // the OS had others, past the 16
};
constexpr u32 kNetLookupsLeft = 8;
// Every address is given `port`. `only`: one family's addresses, or None for both.
bool net_lookup_now(const char* host, u16 port, NetAddrs* out, f64 seconds,
                    NetFamily only = NetFamily::None, i32* err = nullptr);

// The same lookup without waiting (net slice 2, N15): what the net module's thread runs,
// and what net_lookup_now is a call of. The name is checked as above (a refusal is null,
// with *err and the log line); a literal and localhost are answered before it returns. The
// rest runs on the helper (POSIX) or the OS's own (Windows), which calls `done(user)` once
// the answer is there, from its own thread, unless the job was cancelled first: never
// after net_lookup_cancel returns. Null with *err also for Err::Busy (kNetLookupsLeft
// left behind) and when no helper starts.
//   net_lookup_take: true once answered, with *out or *err as net_lookup_now gives them,
//   and the job gone; false while it is still out (the job stays the caller's).
//   net_lookup_cancel: the caller gives up. The job is gone for the caller at once; a
//   helper still waiting on the resolver is left to finish, and counted, as at
//   net_lookup_now's deadline.
// Neither waits, and none of the three is a blocking call.
struct NetLookupJob;
NetLookupJob* net_lookup_start(const char* host, u16 port, NetFamily only, void (*done)(void* user), void* user, i32* err = nullptr);
bool          net_lookup_take(NetLookupJob* job, NetAddrs* out, i32* err);
void          net_lookup_cancel(NetLookupJob* job);

// ---- This machine's addresses (net slice 1, N8) ------------------------------------------
// One of an interface's addresses: an interface with three has three of these, with one
// name and index.
struct NetInterface {
    char    name[64] = {};     // "eth0", "lo"; on Windows the adapter's friendly name
    u32     index = 0;         // what a NetAddr's `scope` holds
    NetAddr addr;              // port 0; a link-local IPv6 one has its scope
    u8      prefix = 0;        // the network's bits: 24 for 192.168.1.9/24
    NetAddr broadcast;         // IPv4, where the interface has one; else family None
    bool    up = false, loopback = false, multicast = false, point_to_point = false;
};
// Calls `fn` once for each address this machine has, in the OS's order, until it says
// false. How many calls were made, or -1 with *err. Blocking, and cheap: for a host that
// wants to say where it can be reached, and to pick an interface for a link-local
// address or a multicast group.
i32 net_interfaces(bool (*fn)(void* user, const NetInterface& i), void* user, i32* err = nullptr);

// ---- Unix-domain sockets, for a thread of its own (KR49) ------------------------------
// A stream socket to a name on this machine, for code that speaks a local protocol (D-Bus,
// a desktop portal) from a thread of its own rather than once per frame: its wait is exact
// and ends when another thread wakes it, and descriptors go across with the bytes. The
// socket is a NetSocket like any other: read, write, flush, write_now and close are the
// same, and so is the frame loop's watch of it.
//
//   NetSocket s; i32 err = 0;
//   if (!net_connect_unix_now("/run/user/1000/bus", NetUnixName::Path, &s, 2.0, &err)) ... os_error_text(err)
//   NetWaker wake; wake.open();
//   for (;;) {                                               // the socket's own thread
//       u8 r = net_wait(s, s.pending() != 0, &wake, -1.0);  // asleep until one of them
//       if (r & kNetWoken) ... another thread called wake.wake()
//       if (r & kNetReadable) { Handle got[kNetMaxHandles]; u32 n = 0; i32 k = s.read_with(buf, cap, got, kNetMaxHandles, &n); ... }
//       if (r & kNetWritable) s.flush();
//   }
//
// POSIX (Linux and macOS); the abstract namespace is Linux's. On Windows the calls that
// are about a Unix-domain socket fail with EAFNOSUPPORT: Windows' AF_UNIX takes paths but
// passes no descriptors, and it is taken up when something there needs it. The waker,
// net_wait and net_wait_many are every OS's, and there wait on TCP sockets.

// What a Unix-domain socket's name is: a path in the file system, or (Linux) a name in the
// abstract namespace, given without its leading NUL.
enum class NetUnixName : u8 { Path, Abstract };

// Connects to a listening Unix-domain socket, waiting up to `seconds` (less than 0: as
// long as it takes). False, with *err: ENOENT (no such socket), ECONNREFUSED (nobody
// listens there), ENAMETOOLONG (longer than the OS takes: 107 bytes on Linux, 103 on
// macOS), EAFNOSUPPORT (Abstract off Linux), ETIMEDOUT.
bool net_connect_unix_now(const char* name, NetUnixName kind, NetSocket* out, f64 seconds, i32* err = nullptr);

// Two Unix-domain stream sockets connected to each other (socketpair): a peer in the same
// process, for tests and for a thread that plays the other end.
bool net_socket_pair(NetSocket* a, NetSocket* b, i32* err = nullptr);

// The most descriptors one read_with takes or one write_now_with sends.
constexpr u32 kNetMaxHandles = 16;

// Wakes a net_wait from another thread. Opened and closed by hand; not moved while open.
struct NetWaker {
    i64 read_end  = -1; // the OS's: an eventfd on Linux (both ends the same), a pipe on macOS,
                        // on Windows an I/O completion port and its bookkeeping (both ends the same;
                        // Windows 10: a datagram socket on loopback connected to itself)
    i64 write_end = -1;
    // Set before open: this waker's thread waits on sockets that another waker's thread
    // waits on too, before or after (net's handshake thread). On Windows its waits are then
    // select's, not a port's: a socket is bound to the first port that waits on it for the
    // rest of its life, and refused by any other (WSAEINVAL). Elsewhere it changes nothing.
    bool shares_sockets = false;
    bool open(i32* err = nullptr);
    void close();
    bool is_open() const { return read_end >= 0; }
    // Any thread, a signal handler too. Wakes the wait under way or the next to begin;
    // wakes before a wait are one wake.
    void wake();
};

// What ended a net_wait: any of them, or 0 when the time ran out.
constexpr u8 kNetReadable = 1; // bytes to read, the end, or an error for the next read to find
constexpr u8 kNetWritable = 2; // only when asked for: room for more
constexpr u8 kNetWoken    = 4; // the waker was woken (and is clear again now)

// Waits until the socket can be read, can be written (when `want_write`), the waker is
// woken (null: none), or `seconds` pass (less than 0: as long as it takes). Exact: no
// slices, so a thread asleep here costs nothing until one of them happens. One thread
// waits on a socket at a time. A socket not open: 0 after the time, as read(seconds).
u8 net_wait(NetSocket& s, bool want_write, NetWaker* waker, f64 seconds);

// A wait on many sockets at once (net slice 2, N12): what a thread that serves many
// connections sleeps in. Each item names a socket (or a listener's socket, or the null
// handle, which is passed over) and what is wanted of it; `got` is what was found
// (kNetReadable, kNetWritable; an error or a hang-up is readable, wanted or not). Ends
// when any item has something, the waker is woken (*woken, if given, says so, and the
// waker is clear again), or `seconds` pass (less than 0: as long as it takes). The number
// of items with something; 0 when only the waker or the time ended it; -1 when the OS
// refused the wait. poll on POSIX, over the array as given: its cost is the count. On
// Windows a wait with a waker sleeps in the waker's completion port, each item registered
// with it again at every wait (the same cost), and a wait with none is select; a socket is
// one waker's at a time while that waker is open. Windows 10 brings no socket to a port:
// there every wait is select, and the waker a socket in it. An item that wants neither reading nor
// writing is still told of a reset on POSIX; on Windows it is heard of when it next wants
// something.
// net_wait is this with one item.
struct NetWaitItem {
    Handle fd;
    bool   want_read  = true;
    bool   want_write = false;
    u8     got        = 0;
};
i32 net_wait_many(NetWaitItem* items, u32 count, NetWaker* waker, f64 seconds, bool* woken = nullptr);

} // namespace kv
