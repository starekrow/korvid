// Korvid net: what a TLS backend gives net (net slice 3). A program reads none of this:
// net_tls fills it in (OpenSSL on Linux, SChannel on Windows), and net's connections ask it.
//
// A backend is a filter, not a socket. net owns the socket, the wait, the deadline and the
// holder's two plaintext rings; the backend turns ciphertext from the socket into plaintext
// for the holder and the holder's plaintext into ciphertext for the socket, in buffers net
// hands it (NetTlsIo), and never touches the socket. Every call is on the net thread, or on
// the caller's thread for the blocking twin, never on two threads at once for one session.
#pragma once
#include "korvid/net/net.h"

namespace kv {

// One step's buffers. The backend uses what it can of the inputs and fills what it can of
// the outputs, saying how much of each; whatever it holds back between steps is its own.
struct NetTlsIo {
    const u8* cin  = nullptr;  u32 cin_len  = 0;  u32 cin_used  = 0;  // ciphertext from the socket
    u8*       cout = nullptr;  u32 cout_cap = 0;  u32 cout_made = 0;  // ciphertext for the socket
    u8*       pin  = nullptr;  u32 pin_cap  = 0;  u32 pin_made  = 0;  // plaintext for the holder
    const u8* pout = nullptr;  u32 pout_len = 0;  u32 pout_used = 0;  // plaintext from the holder
    bool sock_end = false;  // the socket has read its peer's end: nothing comes after `cin`
    bool shut     = false;  // the holder is done writing: send this end's close, once
};

// What a step says, in *flags.
constexpr u32 kNetTlsUp       = 1; // the handshake has ended, and the peer is checked
constexpr u32 kNetTlsPeerEnd  = 2; // the peer's close came, with everything before it given out
constexpr u32 kNetTlsShutSent = 4; // this end's close is in `cout`

struct NetTlsBackend {
    const char* name = "";  // "openssl", "schannel"; a test's
    // A context for one configuration (`tls` and its copies' bytes live as long as the
    // context): the trust store, the identity, the ALPN list. net keeps one per distinct
    // configuration until it detaches. Null with *err (and a log line) when it cannot be
    // made: Err::NoTls when the library is missing, Err::Invalid for a listener with no
    // identity, a Tls name for roots or an identity that do not parse.
    void* (*context)(const NetTls& tls, bool server, i32* err) = nullptr;
    void  (*context_free)(void* ctx) = nullptr;
    // A session on a connection just made. `name` is what is sent as SNI and checked: the
    // ASCII name, or null for an address (`peer` is checked in the certificate's IP
    // entries then). Null with *err.
    void* (*begin)(void* ctx, const char* name, const NetAddr& peer, bool server, i32* err) = nullptr;
    // As much as the buffers allow: the handshake, then records each way. 0, or the error
    // that ends the connection (a Tls name; Err::TlsTruncated when `sock_end` comes before the
    // peer's close). An alert written to `cout` before an error is still sent. The end
    // (kNetTlsPeerEnd) is said only once `cin` is used up and every plaintext byte is given.
    i32   (*step)(void* session, NetTlsIo& io, u32* flags) = nullptr;
    // TLS's fields of NetConnInfo, once the handshake has ended.
    void  (*info)(void* session, NetConnInfo* out) = nullptr;
    void  (*end)(void* session) = nullptr;
    // For /net/tls: the library and the roots, in words; may be null. Any thread.
    void  (*describe)(char* out, u32 cap) = nullptr;
};

// Installs `backend` for every queue and the blocking twin; null: none again (a test's).
// net_tls's engine module calls it at startup; a tool with no engine calls it at its start.
// Not while a connection is being made: at startup.
void net_tls_use(const NetTlsBackend* backend);
const NetTlsBackend* net_tls_backend();

// ---- For tests -------------------------------------------------------------------------------
// Every connection and listener goes through the installed backend's filter as though it
// had asked for TLS with a default NetTls: so that every test of net runs through the seam
// with a filter that copies bytes and does nothing else. Never in a program.
void net_tls_every_connection(bool on);
bool net_tls_every_connection();

} // namespace kv
