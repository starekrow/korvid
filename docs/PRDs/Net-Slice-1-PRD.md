# Net Slice 1 — Addresses and names

Dec 2, 2026 · reviewed Dec 2 (see Decided) · built on Linux Dec 2 and 3 (see Status)

## Goal and exit criteria

The first slice of the networking design ([docs/design/net.md](../design/net.md), slice 1 of
its six). It gives the platform module an address that is IPv4 or IPv6, sockets that take
one, a lookup with a deadline, datagrams, and the machine's own addresses; and it adds a
module, `idna`, that turns a host name as people write it into the name DNS has, with its
Unicode tables in two modules of their own that a program links or does not.

No queue, no thread of the engine's that runs for longer than a lookup, no TLS, no HTTP:
those are the slices after. Nothing here adds an external dependency. What is built is
what the next slice (the `NetQueue`) stands on, and each piece is useful alone: a tool
can already connect to a host by name with a timeout, and a game can already open a UDP
port and find its peers on a LAN.

It is done when:

- `net_addr_parse` reads every form in its table and refuses every form in the other,
  and `net_addr_format` writes back the one canonical form (N1).
- A listener opened on loopback takes a connection to `127.0.0.1` and one to `::1` on the
  same port, and says which address each came from; opened to `Any`, the same from
  another interface's addresses. On a machine with IPv6 off it opens with IPv4 alone and
  says so (N2).
- A client connects to a `NetAddr` of either family, waiting or not, and a connect to an
  address that drops packets ends at its deadline with `Err::TimedOut` (N3).
- A socket half-closed with `shut_write` still reads what the peer sends after (N4).
- `net_lookup_now("localhost", ...)` answers with no resolver; a real name answers with
  addresses of both families where the machine has both; a name that does not exist is
  `Err::NoName`; a resolver that never answers costs the caller its `seconds` and no
  more (N5, N6).
- Two `NetDatagram`s exchange datagrams over `127.0.0.1` and over `::1`; one too large for
  the buffer is counted and cut, never an error; a send to a port nobody holds does not
  break the socket, on any OS; a multicast group joined on loopback hears its sender (N7).
- `net_interfaces` lists loopback and, on the development machine, its real interfaces,
  with both families' addresses (N8).
- With the full tables, every line of Unicode's `IdnaTestV2.txt` and
  `NormalizationTest.txt` passes for the version the tables were made from, and RFC
  3492's sample strings (N9, N10).
- With the small tables, every line of `IdnaTestV2.txt` either gives the full tables'
  answer or is refused as beyond them, never a different name; and with none, an ASCII
  name converts and any other is refused with a log line naming the two modules (N11).
- A program that links `idna` alone carries no Unicode table of `idna`'s, shown by its
  size against the same program with each (N11).
- The CLI over `--cli-port` answers `nc ::1 N` as it answers `nc 127.0.0.1 N`, and every
  existing socket test passes unchanged in what it checks (W2).

## What the code has

Checked Dec 2 on `main` (1b561809).

| ID | Where | What is there now |
|---|---|---|
| N1 | platform `net.h` | No address type. A listener takes a port and a `NetScope`; a client connects to loopback by port (`net_connect_local`). A peer's address is kept only as text in the handle's description (`what[48]`, dev and debug) |
| N2 | `net_posix.cc` (59, 76), `net_win32.cc` (81, 95) | `AF_INET` and `sockaddr_in` written out in four places. `NetScope::Any` is `INADDR_ANY`: IPv4 only. `NetListener::fd` is one handle; `watch.cc` (37, 150, 159) and two tests read it |
| N3 | `net_connect_local`, `net_connect_local_now` | Loopback only. The waiting twin has the deadline and the refusal already (`net_now.cc`), and Windows' two-second refusal is written down |
| N4 | `NetSocket` | `close()` only. No half-close. `TCP_NODELAY` is set at `adopt` and cannot be cleared |
| N5 | platform | No `getaddrinfo` anywhere in the engine |
| N6 | core `os_error.h` | `Err` is errno values, each the local number. A failed lookup has no errno (`EAI_NONAME` is another numbering), and neither will TLS's failures |
| N7 | platform | No datagram socket. The one `SOCK_DGRAM` in the tree is Windows' wake socket (`wake_watch_win32.cc`, 107), private to the watch |
| N8 | platform | Nothing lists interfaces |
| N9 | core `utf8.h`, `casefold.inl` | UTF-8 decode and encode, and simple case folding from a table made by `modules/core/data/casefold.lua` from a checked-in `CaseFolding.txt` (16.0.0), which `core_tests` checks the table against. `utf8.h` says normalization is not here |
| N10 | — | No Punycode, no IDNA |
| W2 | cli `cli_internal.h`, asset_live, goldberg, tool, sockit2m | Each holds a `NetListener` or `NetSocket` and calls `open(port)`, `net_connect_local`, `accept`, `read`, `write`. None names an address |

## What is built

### An address (N1)

`NetAddr` in `korvid/platform/net.h`: plain data, 24 bytes, no pointer.

```cpp
enum class NetFamily : u8 { None, V4, V6 };
struct NetAddr {
    NetFamily family = NetFamily::None;
    u16       port   = 0;        // host order
    u32       scope  = 0;        // an interface's index, for a link-local IPv6 address; else 0
    u8        ip[16] = {};       // V4: the first 4 bytes. Network order
    bool is_loopback() const;  bool is_any() const;  bool is_link_local() const;  bool is_multicast() const;
};
bool net_addr_parse(const char* text, NetAddr* out, u16 default_port = 0);
void net_addr_format(const NetAddr& a, char* out, u32 cap, bool with_port = true); // kNetAddrText bytes hold any
bool net_addr_equal(const NetAddr& a, const NetAddr& b, bool with_port = true);
NetAddr net_addr_loopback(NetFamily f, u16 port);  NetAddr net_addr_any(NetFamily f, u16 port);
```

- **Read**: `127.0.0.1`, `127.0.0.1:80`, `::1`, `[::1]`, `[::1]:80`, `fe80::1%eth0`,
  `[fe80::1%3]:80`, and an IPv6 address with a dotted last part (`::ffff:1.2.3.4`). A
  scope is a name or a number; a name is asked of the OS once, at the parse.
- **Refused**, false with `out` cleared: an empty string, a host name, `1.2.3` and
  `0x7f.1` (the short and hex forms `inet_aton` takes and nobody means), a leading zero
  in a dotted part (octal to some parsers, decimal to others), a port past 65,535, a
  bare IPv6 address followed by `:port` without brackets, anything after the end.
- **Written**: RFC 5952's form (lower case, the longest run of zeros folded once),
  brackets only with a port. One form, so two addresses that are equal print equal.
- **A v4-mapped IPv6 address never leaves the platform.** A peer that arrives as
  `::ffff:1.2.3.4` is handed up as V4 `1.2.3.4`; parsing one gives V4 too. The engine's
  sockets are single-family (below), so this is only for an address read from text.
- The parser is the engine's own: `inet_pton` differs between the C libraries on exactly
  the refused forms, and it does no scopes or ports.

### Sockets of both families (N2, N3, N4)

**The listener holds one socket per family.** The OSes disagree about what one IPv6
socket hears (Linux takes IPv4 too by default, Windows does not, the BSDs differ again),
so every IPv6 socket the engine makes sets `IPV6_V6ONLY`, and a listener that should
hear both has two.

- `NetListener::open(port, scope, &err)` keeps its signature. `Loopback` binds
  `127.0.0.1` and `::1`; `Any` binds `0.0.0.0` and `::`. One port for both: with port 0
  the OS picks for the first and the second binds the same, trying again with a new
  pick, up to 8 times, if the other family has it taken.
- `NetListener::open(const NetAddr& at, &err)` binds exactly that address: one socket.
- **Either family missing is not a failure.** A machine with IPv6 turned off opens with
  IPv4 alone. `families` says what is open (a bit each), and one info line in the log
  says what is not and why. Both failing is the failure, with the first's error.
- `Handle fd` becomes `Handle fds[2]` (V4, V6). `is_open()` is either. `accept()` asks
  the two in turn, starting with the one it did not start with last time, so neither
  starves. `accept(NetAddr* peer)` also says who. The watch's `add(listener)` and
  `platform_watch_add` take both handles; the two tests that read `l.fd` name one.
- `NetSocket` gains `NetAddr peer, local`, filled at `adopt` and at connect.

**Connect to an address.** `net_connect(const NetAddr& to, NetSocket* out, &err)` and
`net_connect_now(to, out, seconds, &err)`, as the `_local` pair is today, which become
calls of these with `127.0.0.1`. The handle's description is the formatted address. A
link-local IPv6 address with no scope is refused, `Err::Invalid`, with a log line that
says a scope is needed and lists the interfaces' names: every OS fails that connect, each
with a different error.

**Half-close and delay.** `NetSocket::shut_write()` flushes what is queued (waiting as
`write_now` does, with its `seconds`), then tells the peer no more is coming; reads go
on. A write after it is refused as a write after `close()` is. A socket that reads its
peer's end is `ended` and still sends; it is `closed` once both ends have said theirs. `set_nodelay(bool)`
changes what `adopt` set.

### Lookup (N5)

```cpp
struct NetAddrs { NetAddr at[16]; u32 count = 0; bool more = false; }; // `more`: the OS had others
bool net_lookup_now(const char* host, u16 port, NetAddrs* out, f64 seconds,
                    NetFamily only = NetFamily::None, i32* err = nullptr);
```

- **A literal address is parsed, not looked up.** `localhost` and any name ending
  `.localhost` are `127.0.0.1` and `::1` without asking anyone (RFC 6761), so a machine
  with no resolver, or one whose hosts file is wrong, still reaches itself.
- **A name must be ASCII** letters, digits, hyphens and dots, 253 bytes at most. Anything
  else is `Err::Invalid` with a log line naming the host and `idna_to_ascii`. The
  platform does not link `idna`.
- **The order is the OS's** (it sorts by RFC 6724 and knows the machine's routes).
  Duplicates are dropped. Addresses of a family the machine has no route for are not
  asked for (`AI_ADDRCONFIG`).
- **The deadline is real.** `getaddrinfo` cannot be stopped, so the call runs on a helper
  thread and the caller waits on it for `seconds`. At the deadline the caller returns
  `Err::TimedOut` and the helper is left to finish and free what it holds. At most 8
  helpers may be left behind at once; a ninth lookup fails at once with `Err::Busy` and
  a log line, because a resolver that has stopped answering should not be given a thread
  per frame. Windows needs no helper: `GetAddrInfoExW` is overlapped and
  `GetAddrInfoExCancel` ends it.
- **Failures by name**: `Err::NoName` (the name does not exist, or has no address of the
  family asked for), `Err::Again` (the resolver could not answer now), `Err::TimedOut`,
  `Err::Busy`. Each OS's own numbers (`EAI_*`, `WSAHOST_NOT_FOUND`) are translated once.
- It is a blocking call: a dev or debug build warns when a paced loop's system makes it
  (`BlockingCall`), as for the file calls. The call a tick makes comes with the queue.

### Errors that are not errno (N6)

`Err` gains names with no errno behind them, numbered from `Err::Own` (`1 << 20`, above
any OS's errno and any Windows socket error), the same number on every OS.
`os_error_text` and `os_error_name` know them. This slice adds one, `NoName` ("no such
host"); the TLS slice adds its six on the same footing. A test walks every `Err` name
and checks it has words and round-trips its name.

### Datagrams (N7)

```cpp
struct NetDatagram {
    Handle fds[2];            // V4, V6, as a listener's
    u16    port = 0;  u8 families = 0;  i32 error = 0;
    u64    sent = 0, received = 0, dropped = 0, truncated = 0, refused = 0;
    bool open(u16 port, NetScope scope = NetScope::Loopback, i32* err = nullptr);
    bool open(const NetAddr& at, i32* err = nullptr);
    void close();
    bool send_to(const NetAddr& to, const void* data, u32 size);
    bool recv_from(void* buf, u32 cap, u32* size, NetAddr* from);          // false: none waiting
    bool recv_from(void* buf, u32 cap, u32* size, NetAddr* from, f64 seconds);
    bool set_broadcast(bool on);                                             // IPv4
    bool join(const NetAddr& group, u32 interface_index = 0);  bool leave(const NetAddr& group, u32 interface_index = 0);
    bool set_multicast(u8 hops, bool loop_back);
};
constexpr u32 kNetDatagramSafe = 1200; // a payload that crosses the internet unfragmented, with room for a tunnel
```

- **Nothing queues.** A datagram the kernel will not take now is dropped and counted
  (`dropped`), and `send_to` says false: a datagram late is a datagram wrong, and its
  sender already has to live with loss.
- **`recv_from` says whether there was one**, and the size apart, since an empty datagram
  is a datagram. One larger than `cap` is cut to `cap` and counted (`truncated`); POSIX
  says so with a flag and Windows with an error, and both become the count.
- **A send to a port nobody holds never breaks the socket.** Windows reports the ICMP
  refusal as `WSAECONNRESET` on a later `recvfrom` of the same socket, to the surprise of
  everyone who meets it; that is turned off (`SIO_UDP_CONNRESET`). Linux reports nothing
  on an unconnected socket. On every OS a refusal that is heard is counted (`refused`)
  and nothing else.
- **`send_to` picks the socket by the destination's family**; a family the socket does
  not have is false with `error` set, logged once.
- **Multicast and broadcast** are options, off until asked for. `join` takes the group
  and an interface's index (0: the OS's choice), for either family.
- **Watched** like a socket: `PlatformWatch::add(datagram)`, `platform_watch_add`, and a
  handle of it is an `Alertable` source.
- No connected UDP, no `sendmmsg`, no path-MTU discovery: a netcode module may ask for
  them, with numbers.

### This machine's addresses (N8)

```cpp
struct NetInterface {
    char name[64];  u32 index;  NetAddr addr;  u8 prefix;  NetAddr broadcast; // V4, where there is one
    bool up, loopback, multicast, point_to_point;
};
i32 net_interfaces(bool (*fn)(void* user, const NetInterface& i), void* user, i32* err = nullptr);
```

One call for each address, in the OS's order; the count, or -1. `getifaddrs` on Linux,
Apple and Android; `GetAdaptersAddresses` on Windows, which brings `iphlpapi` (a system
DLL, as `ws2_32` is). Blocking, and cheap. It is what resolves a scope's name in
`net_addr_parse` and what the refused link-local connect lists.

### idna: Punycode (N9)

A new module, `modules/idna`, depending on `core` alone. Header `korvid/idna/idna.h`. It
holds the rules and no Unicode table (N11, below).

`punycode_encode` and `punycode_decode` (RFC 3492) on one label, code points in and out,
with the overflow checks the RFC asks for. Tested with the RFC's section 7.1 samples and
a round trip of every label in Unicode's test file. Public because a tool may want
them; nothing else needs to call them.

### idna: names (N10)

```cpp
bool idna_to_ascii(const char* name, PathBuf& out, const char** why = nullptr, i32* err = nullptr);
void idna_to_unicode(const char* name, PathBuf& out);
```

As [the design](../design/net.md#international-names-idna) has it: UTS 46,
nontransitional, with the STD3 rules, the hyphen, bidi and joiner checks, and DNS's
lengths. `why` is words for a log, static or in the calling thread's buffer as
`os_error_text`'s are: `label 2 ("xn--a"): not valid Punycode`.

- **ASCII takes a short path**: a name that is all ASCII and has no `xn--` label is lower
  cased and checked for the STD3 rules and lengths without touching a table.
- **`idna_to_unicode`** decodes each `xn--` label that decodes and checks cleanly and
  leaves the rest as they are: it is for showing, and never fails.
- **Bounded**: a name is refused past 1,024 bytes of input before any work, and nothing
  allocates but `out`.
- **A fuzz loop** as a heavy test (`KV_FUZZ_SECONDS`): mutated UTF-8 in; never a crash,
  an accepted name is ASCII within DNS's lengths, and converting it again gives itself.

Nothing in the engine calls `idna` in this slice. The queue does, in the next.

### idna: the tables are the program's choice (N11)

The rules are in `idna`. What they need to know about each code point is data, and the
data is in two other modules. A program's `module.lua` names the one it wants beside
`idna`, or neither:

| the program links | a name that is not ASCII | what it carries |
|---|---|---|
| `idna` | refused: `Err::NotSupported`, and a log line, once, naming `idna_small` and `idna_full` | Punycode and the ASCII path: code only |
| `idna`, `idna_small` | converted exactly as the full tables would, or refused the same way, naming `idna_full` | one table of ranges; a guess of 2 to 4 KB |
| `idna`, `idna_full` | every name, as UTS 46 has it | the mapping, NFC, bidi and joining data; the design's guess was 40 to 60 KB |

`net` and `http` depend on `idna` alone, so a game that talks only to `api.example.com`
pays for no table, and one whose players type host names says so in one word.

**How the tables reach the rules.** Each table module exports one `constinit` record
(`k_idna_small`, `k_idna_full`: pointers and counts, and for the full one its NFC
function) and `idna_use(const IdnaTables*)` installs it. Both are engine modules whose
record's init makes that call, so a program with an engine does nothing but name the
dependency; a tool with no engine calls `idna_use(&k_idna_full)` at its start. With both
linked, the full one wins whatever the order. `idna_tables()` says which is in use
(`"none"`, `"small"`, `"full"`), for a log and the CLI.

**The small tables are exact, not approximate.** An approximation that guesses (lower
case the name and Punycode it) gives a *different host* for the names it gets wrong:
`faß.de` typed with a full-width `ｆ`, or an `é` typed as `e` and a combining accent,
would be looked up, and have its certificate checked, under a name that is not the one
the full rules give. So the small tables answer only where the answer is certain and
simple, and refuse the rest:

- One generated list of ranges: the code points that (a) UTS 46 leaves as they are or
  maps to exactly what core's simple case folding gives (`utf8_fold_cp`, which every
  program already has), (b) normalization can never change or combine with a neighbour
  (NFC quick check Yes, combining class 0), and (c) are not right-to-left. The script
  checks each of the three for every code point, and that the folded result is in the
  list too.
- A label made only of those is folded and encoded: that *is* the full rules' answer,
  with no mapping table, no NFC and no bidi or joiner check needed.
- Any other label is refused: `Err::NotSupported`, `why` naming the code point
  (`label 1: U+0E48 needs idna_full`).
- **What that covers**: Latin with its precomposed accents, Greek, Cyrillic, Chinese,
  Japanese and Korean. **What it refuses**: Arabic and Hebrew (the bidi rule), the
  Indic scripts and Thai (their vowel signs and tone marks are combining marks), any
  name typed in decomposed form (as a name copied from a macOS file name can be), and
  the compatibility forms the full rules would map (full-width letters, ligatures).
- The list's size, and how many of the labels in `IdnaTestV2.txt` it answers, are
  measured and written into Status. If the list comes out near the full tables' size,
  the choice is not worth having, and that is said there too.

**The full tables** are written by `modules/idna_full/data/idna.lua`, run by hand as
`casefold.lua` is, from Unicode 16.0.0's `IdnaMappingTable.txt`, `UnicodeData.txt`
(decompositions, combining classes, bidi classes, marks),
`DerivedNormalizationProps.txt` (what does not compose) and `DerivedJoiningType.txt`.
The same script writes the small list into `modules/idna_small/src/`. The files are
checked in beside the script (Decided 2). Each table records its version, and the tests
refuse one made from another.

- **NFC** is in `idna_full` (`src/nfc.cc`, not a public header), since only the full
  tables need it. Its own test is `NormalizationTest.txt`, every line.
- **The full table's shape** is the slice's to find: ranges with a binary search first,
  as case folding has, and the size written down. A two-stage table is the answer if it
  is much more than the guess, or if a lookup shows in a profile; a host is converted
  once a connection, so it should not.

**Tested three ways.** `idna_tests` links `idna` alone: ASCII, Punycode, and the refusal
with its log line. `idna_small_tests` runs every line of `IdnaTestV2.txt` and holds each
to "refused as beyond the tables, or what the test file says". `idna_full_tests` runs the
two Unicode files whole, and again with both tables linked. The fuzz loop runs in the
small and the full suites; in the small one it also checks each accepted name against
the full rules, which that test binary links for the purpose.

### What already uses a socket (W2)

- **The CLI's listener hears both loopback addresses**, so `nc localhost N` works
  whichever address the machine's `localhost` means. The CLI's session line in a dev
  build shows the peer's formatted address. Nothing else in `cli` changes; its move to
  the queue is the next slice's.
- **asset_live, goldberg, tool**: recompiled against `fds[2]` where they touch it (they
  do not; they call `open`, `accept` and the watch). `net_connect_local` still means
  `127.0.0.1`, so goldberg's port files mean what they did.
- **sockit2m** gains `--v6` (the socket torture over `::1`) and a `datagrams` scenario:
  an echo over UDP at `kNetDatagramSafe`, counted and verified, the rate and the frame
  time reported with the rest. Its numbers on the development laptop go in its README.

## Out of scope

- **`NetQueue`, the net thread, connect by name with the race, connections with bounded
  queues**: net slice 2. A lookup from a tick comes with it.
- **TLS and HTTP**: the slices after.
- **The CLI, asset_live and goldberg on the queue**: net slice 2, with the cost measured.
- **Unix-domain sockets**: unchanged, and still not on Windows.
- **A listener's backlog**, 8 today: left until the queue's listeners say what they need.
- **Reachability, proxies, mDNS**: later slices, or not at all, as the design says.
- **Normalization for paths.** NFC is built here and stays private to `idna_full`. Paths that
  differ only in normalization are still different names.
- **Look-alike names.** Not refused, as the design says.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| N1 | `NetAddr`; `net_addr_parse`, `format`, `equal`; RFC 5952's form; the refused forms refused; no v4-mapped address handed up | P0 |
| N2 | A listener of two single-family sockets: `open(port, scope)` on both, `open(addr)` on one; one family missing is not a failure; `accept(&peer)`; the watch takes both | P0 |
| N3 | `net_connect`, `net_connect_now` to a `NetAddr`; `peer` and `local` on a socket; a link-local address without a scope refused by name | P0 |
| N5 | `net_lookup_now` with a real deadline, literals and `localhost` answered without the resolver, non-ASCII refused toward `idna`; at most 8 helpers left behind | P0 |
| N6 | `Err`'s own range, `Err::NoName`, words and names for both | P0 |
| N10 | `idna_to_ascii`, `idna_to_unicode`; with `idna_full`, generated tables at Unicode 16.0.0, NFC, `IdnaTestV2.txt` and `NormalizationTest.txt`, every line; a fuzz loop | P0 |
| N11 | The tables a program's choice: `idna` alone refuses what is not ASCII, by name; `idna_small` answers exactly or refuses, never differently from `idna_full`; `idna_use`, `idna_tables`; sizes measured | P0 |
| N9 | `punycode_encode`, `punycode_decode`; RFC 3492's samples | P0 |
| N7 | `NetDatagram` on both families; nothing queued; cut and refused datagrams counted, never fatal; broadcast, multicast; watched | P1 |
| N4 | `shut_write`, `set_nodelay` | P1 |
| N8 | `net_interfaces` | P1 |
| W2 | The CLI on both loopback addresses; every user of a socket builds and passes as before; sockit2m's `--v6` and `datagrams` | P1 |
| W1 | Every game's demo hashes and render-gate's pictures as they were | P0 |
| R14 | Module pages and quick references change with their headers (platform's; new pages for `idna`, `idna_small` and `idna_full`); `docs/tasks.md` gains its lines; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **Addresses** (N1, N6): `NetAddr`, the parser and the formatter, `Err`'s own range.
   No socket changes. The parser's tables of accepted and refused forms are the test,
   with a fuzz loop that parses, formats and parses again.
2. **Both families** (N2, N3, N4, W2's CLI line): the listener's two sockets, connect to
   an address, `peer`, `shut_write`. Every existing socket test still passes; new ones
   run each case over `127.0.0.1` and `::1`. The no-IPv6 case is tested by a listener
   told to skip a family, and once by hand with IPv6 off (`sysctl
   net.ipv6.conf.all.disable_ipv6=1`).
3. **Lookup and interfaces** (N5, N8): the helper thread and its cap, tested against a
   resolver that is the test's own: a UDP socket on loopback that answers, answers
   wrongly, or never answers, reached by pointing the lookup at it where the OS allows
   (`RES_OPTIONS`, a network namespace) and by a test seam in front of `getaddrinfo`
   where it does not.
4. **Datagrams** (N7): `NetDatagram`, its watch, multicast on loopback; sockit2m's two
   scenarios, and its numbers.
5. **idna** (N9, N10, N11): Punycode and the ASCII path with no table; then the full
   tables, NFC and Unicode's two test files; then the small list, held against the full
   rules, and the three sizes. Independent of milestones 2 to 4: it can be built beside
   them.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone; platform, the three idna modules and cli under `--sanitize address,undefined`, and platform
under `--sanitize thread` after milestone 3 (the helper threads). The fuzz loops a minute
each after milestones 1 and 5. A real lookup of a real name, and a real connect over IPv6
to another machine, are checked by hand once and written into Status: `kormake test`
never touches a network beyond loopback, and never a resolver that is not its own. The
Win32 halves are written, not built; macOS and Android are a catch-up of their own, as
slices 14 to 17 were, and `getifaddrs` on Android is checked against the toolchain's API
level there.

## Decided

Dec 2, 2026, at review.

1. **A loopback listener hears `::1` as well as `127.0.0.1`.** `localhost` works
   whichever way the machine resolves it, and `--cli-port` opens both.
2. **The Unicode data files are checked in** under `modules/idna_full/data`, as
   `CaseFolding.txt` is: a build never fetches, and the tests read them. A few megabytes
   together, where `CaseFolding.txt` is 86 KB.
3. **`NetListener::fd` becomes `fds[2]`**, a breaking change to a public field. Not a
   second listener type for two families.
4. **A helper thread per lookup, 8 left behind at most**, in `platform`.
5. **`idna` takes a `PathBuf` for its output.** It is not a path; a name for the type
   that says both is a change outside this slice.
6. **This is Net Slice 1**, in a series of its own (`Net-Slice-N-PRD.md`), not an engine
   slice. The queue is net slice 2.
7. **The tables are the program's choice**, of three: none, the small list, the full
   tables (N11). The first draft had one module with the full tables always in.
8. **A program that names no table gets none.** `net` depends on `idna` alone; a name
   that is not ASCII is refused, and the log says which module to add. Not `idna_small`
   by default: a program links what it names. Looked at again if the small list's
   measured size makes the default cheap enough to be worth an exception.

## Status

Built Dec 2 and 3, 2026, on Linux (x86-64, GCC, kernel 7.0), one commit a milestone and two
for the fifth. The Win32 halves are written and have never been compiled. macOS and Android
are not started. (macOS built Dec 5, with net slices 2 to 4's: see net slice 2's Status, "The macOS
catch-up".)

**What was checked.**

- `kormake test` on linux-debug, linux-dev and linux-ship after each milestone, every suite
  run (`ninja -k 0`, since `kormake test` stops at the first failure). All pass but two
  `fs_watch shares` checks in `platform_tests`, which fail on `main` too on this machine: its
  document portal directory has nothing mounted on it.
  (Since fixed, in the test: it took the directory's existing for a mount. It now asks
  whether anything is mounted there, and tries gvfs's mount as well.)
- platform, cli and the three idna modules under `--sanitize address,undefined`; platform
  under `--sanitize thread` after milestone 3.
- The fuzz loops, a minute each under address,undefined: addresses, 51.6 million rounds;
  names with the full tables, 5.2 million; names with the small table against the full,
  39 million in four minutes, after the two finds below were fixed.
- `tools/determinism-check.sh` passes. `tools/render-gate.sh linux`: the gallery's ten
  pictures match; it reports two failures that are not this slice's (the `fs_watch` checks
  again, and no shader baseline taken at `main`).

**By hand, as Verification asks.**

- `net_lookup_now("example.com")` gave two IPv6 and two IPv4 addresses in 43 ms, and
  `net_connect_now` reached all four on port 80, the IPv6 ones from the machine's global
  address.
- Against a UDP resolver of the test's own in a network namespace: NXDOMAIN gave
  `Err::NoName`, SERVFAIL `Err::Again`, and no answer `Err::TimedOut` at 1.500 s of 1.5.
- In a namespace with IPv6 off, `platform_tests` and `cli_tests` pass on IPv4 alone.
- hello's CLI answered `nc` over `::1` and over `127.0.0.1`.
- Multicast on the wired interface, both families: a joined socket heard the group, one
  that had left did not, and with loop-back off the sender did not hear itself. IPv6
  multicast is not in `platform_tests` on Linux: `lo` is not a multicast interface.

**sockit2m** (dev build, the development laptop): its README has the table. Datagram echo
3,840 a second in engine mode at 60 Hz and 133,000 direct over IPv4, 122,000 over `::1`,
none lost or wrong; TCP over `::1` equal to `127.0.0.1` in engine mode.

**idna, measured** (N10, N11; linux-ship, `size`):

| what | bytes |
|---|---|
| `idna`: the rules and Punycode, code only | 13,820 |
| `idna_small` | 3,447, of which the list is 3,136 |
| `idna_full` | 66,257, of which the tables are 63,306 |
| one small program linked with none, the small, the full | 315,111; 318,639; 381,575 |

- **The full tables are 63 KB, just past the design's guess of 40 to 60**, as ranges with a
  binary search: the mapping 28,214 bytes, NFC 28,876, the bidi and joining classes 6,216.
  No two-stage table. Two shapes got the mapping there from 47 KB: a run that is "as core's
  case folding has it", and one that is "its canonical decomposition", which the NFC table
  holds already.
- **The small list is 784 entries for 145,005 code points**, inside the guess of 2 to 4 KB
  and a twentieth of the full tables, so the choice is worth having.
- **`IdnaTestV2.txt`**: 6,387 lines read and 2 left out (half a surrogate pair, which
  UTF-8 cannot carry). With the full tables every line agrees, 612 names taken. With the
  small table, of the 598 names beyond ASCII that the file takes, 141 are converted and
  the rest refused as beyond it; none differently from the full tables. The file is made
  of hard cases, so that is a measure of exactness and not of coverage.
- **`NormalizationTest.txt`**: every line, and every code point its first part does not
  list.
- **Every code point alone as a label** gets the same answer from the small table as from
  the full, or a refusal as beyond it.

**What the slice found, and where it left the PRD.**

1. **The small table must look at every code point of a label before calling anything
   wrong.** The fuzz loop found `xn--bⓄch-kva`: the small rules said "xn-- and a character
   that is not ASCII", but UTS 46 maps the circled O to `o` first and takes the name. The
   same goes for a label too long until its soft hyphens are dropped. So `Err::Invalid`
   from the small table is only given for a label made wholly of the list's code points.
   Its second find was the same mistake from inside the list: a long s (`ſ`) folds to `s`,
   so a label is folded before its `xn--` is read, as UTS 46 maps before it decodes.
2. **One dot at the end is kept**, where UTS 46 with VerifyDnsLength refuses it. The test
   takes the file's answer for those 66 lines when it is within DNS's lengths without the
   dot.
3. **Thai is not refused whole.** A Thai word of plain letters converts with the small
   table; one with a vowel sign or tone mark does not. N11's list said Thai is refused.
4. **Final sigma is refused by the small table.** Folding makes it `σ` and UTS 46 keeps it.
5. **The table record carries functions for the full tables** (`IdnaFull`: map, NFC,
   classes), not only pointers and counts: their shape stays `idna_full`'s to change.
6. **`idna_use(nullptr)` does not rearm the log line.** It is said once a process.
7. **A port taken in one family fails the open.** Only a family the machine does not have
   is "missing".
8. **`net_lookup_now` refuses a name whose last label is a number** (`1.2.3`), which glibc
   would read as `1.2.0.3`, and a literal with a port.
9. **`set_multicast` takes the interface its sends leave by.** Without it a group joined on
   loopback never hears its sender.
10. **Scopes print as an index** (`fe80::1%3`), and a port with a leading zero is refused.
11. **A peer's end no longer closes the socket** (after the slice's milestones). `read`
    says -1 and sets a new field, `ended`; writes go on, so a `NetSocket` answers a
    peer's half-close. `closed` now means over both ways: a failure, or both ends having
    said theirs. An owner that dropped a connection on `closed` alone drops it on
    `ended` too: `cli` and goldberg did, and do. `cli` keeps a half-closed session until
    its answer has gone, so `echo pwd | nc -N 127.0.0.1 PORT` prints the answer (it
    printed nothing before); checked by hand with `nc -N` and with a Python peer that
    sends, shuts its writes and reads to the end, against goldberg's `--cli-port`.
12. **Two programs share a UDP port when both ask** (after the slice's milestones):
    `NetDatagram::shared`, set before `open`, off by default. `SO_REUSEADDR` and
    `SO_REUSEPORT` on POSIX, `SO_REUSEADDR` in place of `SO_EXCLUSIVEADDRUSE` on Windows
    (written, not built). A group's or a broadcast's datagrams reach every holder; one
    sent to the port by address reaches one of them. The test runs its own binary as
    the second program. By hand: a Python socket holding the port with both options and
    the engine's in another process each heard one datagram sent to the group, and the
    engine's open was refused (`Err::AddrInUse`) against a holder that had not asked,
    and when it had not asked itself.
13. **sockit2m's leak check passes** (after the slice's milestones). The five allocations
    it reported after every engine scenario were the platform's D-Bus connection's, made
    on its thread after the program's baseline, and freed at shutdown: no leak. A
    scenario now answers for its jobs' memory, counted through an allocator of the
    program's, and the exit for everything. A leak planted in the socket job is reported.

**Left open.**

- **The Win32 halves**: `net_win32.cc`, `net_lookup_win32.cc`, the `iphlpapi` delay load.
  Built Dec 4, with net slice 2's: see its Status, "The Windows catch-up".
- **`getifaddrs` on Android** against the toolchain's API level: with the Android catch-up.
