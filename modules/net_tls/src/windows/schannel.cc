// Korvid net_tls: SChannel, Windows' own TLS (docs/design/net.md, TLS; net slice 3 M6). An
// SCH_CREDENTIALS credential a context (TLS 1.3 needs it; SCHANNEL_CRED stops at 1.2), and a
// security context a session, fed net's ciphertext through buffers: SChannel never sees the
// socket, as OpenSSL's memory BIOs never do on Linux.
//
// SChannel shakes hands and the engine checks the peer (SCH_CRED_MANUAL_CRED_VALIDATION): the
// chain by CertGetCertificateChain, under the system's engine or one whose only roots are the
// NetTls's (hExclusiveRoot), and the name by CertVerifyCertificateChainPolicy's SSL policy. The
// check runs as soon as SChannel has the peer's certificate, before this end's next flight goes
// out, so a peer refused hears an alert in place of this end's Finished and its handshake fails
// too. No revocation is checked (Decided 3).
//
// Records: SChannel decrypts a whole record in place, so ciphertext from `cin` gathers in the
// session's own buffer until a record is there, and plaintext the holder has no room for waits
// in another. Neither is filled past about a record: backpressure holds as it does on Linux.
// KV_NET_TLS13=0 turns TLS 1.3 off, Windows 10's path, to test it on 11 (Decided 8).
#if defined(_WIN32)
#include "korvid/net_tls/module.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/sha256.h"
#include <new>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#define SECURITY_WIN32
#include <security.h>
#include <subauth.h>
#define SCHANNEL_USE_BLACKLISTS
#include <schannel.h>
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "ncrypt.lib")

// wininet.h's, for the SSL policy's fdwChecks; that header is not wanted for two numbers.
#ifndef SECURITY_FLAG_IGNORE_REVOCATION
#define SECURITY_FLAG_IGNORE_REVOCATION 0x00000080
#define SECURITY_FLAG_IGNORE_UNKNOWN_CA 0x00000100
#endif

namespace kv {

namespace {

// ---- Words ---------------------------------------------------------------------------------

// Windows' own words for an error, for a log line. Trailing newline and period trimmed.
void win_words(DWORD code, char* out, u32 cap) {
    wchar_t w[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, w, 256, nullptr);
    int len = n ? WideCharToMultiByte(CP_UTF8, 0, w, (int)n, out, (int)cap - 1, nullptr, nullptr) : 0;
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' || out[len - 1] == ' ' || out[len - 1] == '.')) --len;
    if (len <= 0) len = format(out, cap, "0x%08lx", (unsigned long)code);
    else len += format(out + len, cap - (u32)len, " (0x%08lx)", (unsigned long)code);
    out[len < (int)cap ? len : (int)cap - 1] = 0;
}

// UTF-8 to UTF-16 into `out`; false if it does not fit.
bool widen(const char* s, wchar_t* out, int cap) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    return n > 0;
}

// The OS's build, for /net/tls: "Windows 10.0.26300". RtlGetVersion tells the truth where
// GetVersionEx answers what the manifest claims.
void os_build(char* out, u32 cap) {
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn get = nt ? (RtlGetVersionFn)(void*)GetProcAddress(nt, "RtlGetVersion") : nullptr;
    if (get && get(&v) == 0) format(out, cap, "Windows %lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    else format(out, cap, "Windows");
}

bool tls13_off() {
    const char* v = getenv("KV_NET_TLS13");
    return v && v[0] == '0';
}

u32 g_contexts = 0; // atomic: held now, for /net/tls

// ---- Contexts ----------------------------------------------------------------------------

struct Ctx {
    CredHandle      cred{};
    bool            server = false;
    bool            check_nothing = false; // NetTrust::None (dev and debug): nothing verified, a warning a connection
    bool            require_peer = false;  // a listener's: a client's certificate, chained to `roots`
    NetTrust        trust = NetTrust::System;
    HCERTSTORE      roots = nullptr;       // `roots`, parsed: the self-signed, trust anchors (SystemAnd, Only, require_peer)
    HCERTSTORE      extra = nullptr;       // and the rest: intermediates, a chain's to complete, never trusted alone
    HCERTCHAINENGINE only = nullptr;       // an engine whose only roots are `roots`
    HCERTSTORE      id_store = nullptr;    // the identity's store (PKCS#12, or the user's MY)
    PCCERT_CONTEXT  id = nullptr;          // its certificate, with a key
    bool            key_made = false;      // the key was put in the user's key store for this context
    Span<const u8>  pins;                  // the NetTls's, which lives as long as the context
    u8              alpn[300];             // SEC_APPLICATION_PROTOCOLS, ready for an input buffer
    u32             alpn_len = 0;
};

// "kv/2,kv/1" in ALPN's wire form. False for a name past 255 bytes or a list past `cap`.
bool alpn_wire(const char* list, u8* out, u32 cap, u32* len) {
    *len = 0;
    for (const char* p = list; *p;) {
        const char* end = strchr(p, ',');
        u32 n = end ? (u32)(end - p) : (u32)strlen(p);
        if (n > 255 || *len + 1 + n > cap) return false;
        if (n) { out[(*len)++] = (u8)n; memcpy(out + *len, p, n); *len += n; }
        p += n + (end ? 1 : 0);
    }
    return true;
}

// PEM certificates into two new memory stores, as OpenSSL's store has them: the self-signed
// are trust anchors (`*anchors`), and any other is an intermediate (`*extra`), which completes a
// chain to an anchor but is no trust of its own. False (and *err) when there is none or one
// does not parse.
bool parse_roots(Span<const u8> pem, HCERTSTORE* anchors, HCERTSTORE* extra, i32* err) {
    *anchors = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    *extra = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    if (!*anchors || !*extra) { *err = Err::NoMemory; return false; }
    static const char kBegin[] = "-----BEGIN CERTIFICATE-----", kEnd[] = "-----END CERTIFICATE-----";
    const char* t = (const char*)pem.data;
    u32 len = pem.len, n = 0;
    bool bad = false;
    for (u32 at = 0; at < len && !bad;) {
        const char* b = nullptr;
        for (u32 i = at; i + sizeof kBegin - 1 <= len; ++i)
            if (!memcmp(t + i, kBegin, sizeof kBegin - 1)) { b = t + i; break; }
        if (!b) break;
        const char* e = nullptr;
        for (const char* i = b; i + sizeof kEnd - 1 <= t + len; ++i)
            if (!memcmp(i, kEnd, sizeof kEnd - 1)) { e = i + sizeof kEnd - 1; break; }
        if (!e) { bad = true; break; }
        DWORD der_len = 0;
        if (!CryptStringToBinaryA(b, (DWORD)(e - b), CRYPT_STRING_BASE64HEADER, nullptr, &der_len, nullptr, nullptr)) { bad = true; break; }
        BYTE* der = (BYTE*)mem_alloc(der_len);
        PCCERT_CONTEXT x = der && CryptStringToBinaryA(b, (DWORD)(e - b), CRYPT_STRING_BASE64HEADER, der, &der_len, nullptr, nullptr)
                               ? CertCreateCertificateContext(X509_ASN_ENCODING, der, der_len) : nullptr;
        if (der) mem_free(der);
        if (!x) { bad = true; break; }
        bool self = CertCompareCertificateName(X509_ASN_ENCODING, &x->pCertInfo->Subject, &x->pCertInfo->Issuer) != 0;
        bool ok = CertAddCertificateContextToStore(self ? *anchors : *extra, x, CERT_STORE_ADD_REPLACE_EXISTING, nullptr) != 0;
        CertFreeCertificateContext(x);
        if (!ok) { bad = true; break; }
        ++n;
        at = (u32)(e - t);
    }
    if (bad || !n) {
        KV_WARN("net_tls", "NetTls roots: %s in %u bytes", bad ? "a PEM certificate that does not parse" : "no PEM certificate", pem.len);
        *err = Err::Malformed;
        return false;
    }
    return true;
}

// The identity: a PKCS#12 blob's certificate and key, or a thumbprint (SHA-1, in hex) in the
// user's MY store. A client's key never reaches the disk (PKCS12_NO_PERSIST_KEY). A listener's
// must: SChannel will not make a server's credential with a key held in memory alone
// (SEC_E_NO_CREDENTIALS). So a listener's goes into the user's CNG key store under a name of
// its own and is deleted with the context (`key_made`); a process that dies first leaves it there.
bool use_identity(Ctx& c, const NetIdentity& id, bool persist, i32* err) {
    if (id.stored) {
        u8 thumb[20];
        u32 n = 0;
        for (const char* p = id.stored; *p && n < 40; ++p) {
            char ch = *p;
            if (ch == ' ' || ch == ':') continue;
            int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
            if (v < 0) { n = 99; break; }
            if (n % 2 == 0) thumb[n / 2] = (u8)(v << 4); else thumb[n / 2] |= (u8)v;
            ++n;
        }
        if (n != 40) {
            KV_WARN("net_tls", "NetIdentity::stored \"%s\" is not a certificate's thumbprint (SHA-1, 40 hex digits)", id.stored);
            *err = Err::Invalid;
            return false;
        }
        c.id_store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_READONLY_FLAG | CERT_STORE_OPEN_EXISTING_FLAG, L"MY");
        CRYPT_HASH_BLOB h{20, thumb};
        c.id = c.id_store ? CertFindCertificateInStore(c.id_store, X509_ASN_ENCODING, 0, CERT_FIND_HASH, &h, nullptr) : nullptr;
        if (!c.id) {
            KV_WARN("net_tls", "NetIdentity::stored: no certificate %s in the user's store \"MY\"", id.stored);
            *err = Err::NotFound;
            return false;
        }
        return true;
    }
    CRYPT_DATA_BLOB blob{id.pkcs12.len, (BYTE*)id.pkcs12.data};
    wchar_t pw[256];
    if (!widen(id.password ? id.password : "", pw, 256)) { *err = Err::Invalid; return false; }
    if (PFXIsPFXBlob(&blob)) c.id_store = PFXImportCertStore(&blob, pw, persist ? PKCS12_ALWAYS_CNG_KSP : PKCS12_NO_PERSIST_KEY);
    SecureZeroMemory(pw, sizeof pw);
    if (c.id_store) c.id = CertFindCertificateInStore(c.id_store, X509_ASN_ENCODING, 0, CERT_FIND_HAS_PRIVATE_KEY, nullptr, nullptr);
    c.key_made = persist && c.id_store;
    if (!c.id) {
        char why[200];
        win_words(GetLastError(), why, sizeof why);
        KV_WARN("net_tls", "NetIdentity: not a PKCS#12 blob this password opens, with a key (%s)", why);
        *err = Err::Malformed;
        return false;
    }
    return true;
}

void ctx_free(void* p) {
    Ctx* c = (Ctx*)p;
    if (SecIsValidHandle(&c->cred)) FreeCredentialsHandle(&c->cred);
    if (c->only) CertFreeCertificateChainEngine(c->only);
    if (c->roots) CertCloseStore(c->roots, 0);
    if (c->extra) CertCloseStore(c->extra, 0);
    if (c->id && c->key_made) {
        // The listener's key, out of the user's key store again (NCryptDeleteKey frees the handle).
        NCRYPT_KEY_HANDLE key = 0;
        DWORD spec = 0;
        BOOL free_it = FALSE;
        if (CryptAcquireCertificatePrivateKey(c->id, CRYPT_ACQUIRE_ONLY_NCRYPT_KEY_FLAG | CRYPT_ACQUIRE_SILENT_FLAG, nullptr, &key, &spec, &free_it) && key) {
            if (NCryptDeleteKey(key, 0) != ERROR_SUCCESS && free_it) NCryptFreeObject(key);
        }
    }
    if (c->id) CertFreeCertificateContext(c->id);
    if (c->id_store) CertCloseStore(c->id_store, 0);
    c->~Ctx();
    mem_free(c);
    atomic_sub_fetch(&g_contexts, 1u, MO_RELAXED);
}

void* ctx_make(const NetTls& tls, bool server, i32* err) {
    bool check_nothing = false;
#if KV_DEV || KV_DEBUG
    check_nothing = tls.trust == NetTrust::None;
#endif
    const char* invalid = nullptr;
    if (tls.pins.len % 32) invalid = "NetTls::pins is SHA-256 hashes, 32 bytes each";
    else if (tls.pins.len && check_nothing) invalid = "pins narrow a verified chain, and NetTrust::None verifies nothing";
    else if (server && tls.require_peer && !tls.roots.len) invalid = "require_peer needs the roots a client's certificate must chain to";
    else if (!server && tls.require_peer) invalid = "require_peer is a listener's";
    if (invalid) {
        KV_WARN("net_tls", "NetTls: %s", invalid);
        *err = Err::Invalid;
        return nullptr;
    }
    u8 wire[256];
    u32 wire_len = 0;
    if (tls.alpn && !alpn_wire(tls.alpn, wire, sizeof wire, &wire_len)) {
        KV_WARN("net_tls", "NetTls::alpn \"%s\": a name past 255 bytes, or the list past 255", tls.alpn);
        *err = Err::Invalid;
        return nullptr;
    }
    if (server && !tls.identity.pkcs12.len && !tls.identity.stored) {
        KV_WARN("net_tls", "a TLS listener needs an identity (NetTls::identity): its certificate and key");
        *err = Err::Invalid;
        return nullptr;
    }
    if (!server && !check_nothing && tls.trust == NetTrust::Only && !tls.roots.len) {
        KV_WARN("net_tls", "NetTrust::Only with no roots trusts nothing");
        *err = Err::Invalid;
        return nullptr;
    }
    Ctx* c = mem_new<Ctx>();
    if (!c) { *err = Err::NoMemory; return nullptr; }
    atomic_add_fetch(&g_contexts, 1u, MO_RELAXED);
    SecInvalidateHandle(&c->cred);
    c->server = server;
    c->check_nothing = check_nothing;
    c->require_peer = server && tls.require_peer;
    c->trust = tls.trust;
    c->pins = tls.pins;
    bool ok = true;
    bool want_roots = tls.roots.len && (c->require_peer || (!server && !check_nothing && tls.trust != NetTrust::System));
    if (want_roots) {
        ok = parse_roots(tls.roots, &c->roots, &c->extra, err);
        if (ok) {
            CERT_CHAIN_ENGINE_CONFIG cfg{};
            cfg.cbSize = sizeof cfg;
            cfg.hExclusiveRoot = c->roots;
            if (!CertCreateCertificateChainEngine(&cfg, &c->only)) {
                char why[200];
                win_words(GetLastError(), why, sizeof why);
                KV_WARN("net_tls", "NetTls roots: no chain engine of their own (%s)", why);
                *err = Err::Invalid;
                ok = false;
            }
        }
    }
    if (ok && (server || tls.identity.pkcs12.len || tls.identity.stored)) ok = use_identity(*c, tls.identity, true, err);
    if (ok && wire_len) {
        // SEC_APPLICATION_PROTOCOLS: one list, ALPN's.
        SEC_APPLICATION_PROTOCOLS* ap = (SEC_APPLICATION_PROTOCOLS*)c->alpn;
        ap->ProtocolListsSize = (unsigned long)(offsetof(SEC_APPLICATION_PROTOCOL_LIST, ProtocolList) + wire_len);
        ap->ProtocolLists[0].ProtoNegoExt = SecApplicationProtocolNegotiationExt_ALPN;
        ap->ProtocolLists[0].ProtocolListSize = (unsigned short)wire_len;
        memcpy(ap->ProtocolLists[0].ProtocolList, wire, wire_len);
        c->alpn_len = (u32)(offsetof(SEC_APPLICATION_PROTOCOLS, ProtocolLists) + ap->ProtocolListsSize);
    }
    if (ok) {
        // 1.2 the floor, nothing lowers it; 1.3 unless turned off.
        TLS_PARAMETERS tp{};
        tp.grbitDisabledProtocols = (DWORD)~(SP_PROT_TLS1_2 | (tls13_off() ? 0 : SP_PROT_TLS1_3));
        SCH_CREDENTIALS sc{};
        sc.dwVersion = SCH_CREDENTIALS_VERSION;
        sc.cTlsParameters = 1;
        sc.pTlsParameters = &tp;
        if (c->id) { sc.cCreds = 1; sc.paCred = &c->id; }
        sc.dwFlags = SCH_USE_STRONG_CRYPTO;
        if (server) sc.dwFlags |= SCH_CRED_DISABLE_RECONNECTS | SCH_CRED_NO_SYSTEM_MAPPER; // a full handshake each connect, as on Linux
        else sc.dwFlags |= SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_NO_SERVERNAME_CHECK;
        TimeStamp expiry;
        SECURITY_STATUS st = AcquireCredentialsHandleW(nullptr, (LPWSTR)UNISP_NAME_W, server ? SECPKG_CRED_INBOUND : SECPKG_CRED_OUTBOUND,
                                                       nullptr, &sc, nullptr, nullptr, &c->cred, &expiry);
        if (st != SEC_E_OK) {
            char why[200];
            win_words((DWORD)st, why, sizeof why);
            KV_WARN("net_tls", "SChannel would not make a %s credential (%s)", server ? "listener's" : "client's", why);
            *err = st == SEC_E_UNKNOWN_CREDENTIALS || st == SEC_E_NO_CREDENTIALS ? Err::Malformed : Err::NoTls;
            SecInvalidateHandle(&c->cred);
            ok = false;
        }
    }
    if (!ok) {
        if (!*err) *err = Err::Invalid;
        ctx_free(c);
        return nullptr;
    }
    return c;
}

// ---- Sessions ----------------------------------------------------------------------------

constexpr u32 kInCap = 40 * 1024;   // ciphertext gathering into a record: a record, and a flight's
constexpr u32 kPlainCap = 17 * 1024; // one record's plaintext the holder had no room for

struct Session {
    const Ctx*  ctx;
    CtxtHandle  h;
    bool        have_h, server, up, checked, peer_closed, end_said, shut_done, shut_said, failed;
    bool        asked;               // a client the server asked for a certificate (TLS 1.2)
    u8          flights;             // a client's handshake flights sent: its hello is the first
    SecPkgContext_StreamSizes sizes;
    char        who[300];            // for log lines: the name, or the address
    wchar_t     target[256];         // what ISC is given: SNI and the session cache's key
    char        check_name[256];     // the name checked: a host name, or an address's text
    u8*         in;  u32 in_len;     // ciphertext gathering (kInCap)
    u8*         plain; u32 plain_at, plain_len; // plaintext waiting for room (kPlainCap)
    u8*         out; u32 out_at, out_len, out_cap; // ciphertext for `cout`, a token or records
};

bool out_put(Session& s, const void* p, u32 n) {
    if (s.out_at && s.out_at == s.out_len) s.out_at = s.out_len = 0;
    if (s.out_len + n > s.out_cap) {
        if (s.out_at) { memmove(s.out, s.out + s.out_at, s.out_len - s.out_at); s.out_len -= s.out_at; s.out_at = 0; }
        if (s.out_len + n > s.out_cap) {
            u32 cap = s.out_cap * 2;
            while (cap < s.out_len + n) cap *= 2;
            u8* more = (u8*)mem_alloc(cap);
            if (!more) return false;
            memcpy(more, s.out, s.out_len);
            mem_free(s.out);
            s.out = more;
            s.out_cap = cap;
        }
    }
    memcpy(s.out + s.out_len, p, n);
    s.out_len += n;
    return true;
}

void* begin(void* ctx, const char* name, const NetAddr& peer, bool server, i32* err) {
    Ctx& c = *(Ctx*)ctx;
    Session* s = mem_new<Session>();
    if (!s) { *err = Err::NoMemory; return nullptr; }
    SecInvalidateHandle(&s->h);
    s->ctx = &c;
    s->server = server;
    s->in = (u8*)mem_alloc(kInCap);
    s->plain = (u8*)mem_alloc(kPlainCap);
    s->out_cap = 20 * 1024;
    s->out = (u8*)mem_alloc(s->out_cap);
    if (!s->in || !s->plain || !s->out) {
        if (s->in) mem_free(s->in);
        if (s->plain) mem_free(s->plain);
        if (s->out) mem_free(s->out);
        mem_free(s);
        *err = Err::NoMemory;
        return nullptr;
    }
    char addr[kNetAddrText];
    net_addr_format(peer, addr, sizeof addr);
    format(s->who, sizeof s->who, "%s", name ? name : addr);
    if (!server) {
        // A host name is sent as SNI and checked; an address (a literal given as the name, or
        // none) is checked against the certificate's IP entries, and no SNI goes (RFC 6066).
        NetAddr literal;
        if (name && !net_addr_parse(name, &literal)) {
            format(s->check_name, sizeof s->check_name, "%s", name);
            widen(name, s->target, 256);
        } else {
            net_addr_format(name ? literal : peer, s->check_name, sizeof s->check_name, false);
        }
        if (c.check_nothing) KV_WARN("net_tls", "TLS to %s: NetTrust::None, nothing is checked (dev and debug only)", s->who);
    }
    return s;
}

// A failure of SChannel's, by name, with Windows' words in a log line.
i32 failed(Session& s, SECURITY_STATUS st, const char* where) {
    i32 err = Err::TlsProtocol;
    switch (st) {
    // This end's certificate, as the peer judged it: its alert, as SChannel names it. On a
    // client every certificate check of the peer's is the engine's own, so a certificate
    // error here is about this end's.
    case SEC_E_CERT_UNKNOWN: case SEC_E_CERT_EXPIRED: case SEC_E_UNTRUSTED_ROOT: case SEC_E_WRONG_PRINCIPAL:
    case SEC_E_ISSUING_CA_UNTRUSTED: case SEC_E_ISSUING_CA_UNTRUSTED_KDC: case SEC_E_NO_CREDENTIALS:
    case SEC_E_CERT_WRONG_USAGE: case SEC_E_UNKNOWN_CREDENTIALS: case CRYPT_E_REVOKED:
        err = s.server ? Err::TlsUntrusted : Err::TlsIdentity;
        break;
    case SEC_E_INSUFFICIENT_MEMORY: err = Err::NoMemory; break;
    // TLS 1.2: a server's alert after a client's second flight, which holds its certificate
    // (empty, if it has none), comes to SChannel's client as a token it cannot read. A
    // certificate the server asked for, or one this end has, refused: the likeliest by far.
    // In TLS 1.3 that flight ends the client's handshake, and a refusal comes on the stream.
    case SEC_E_INVALID_TOKEN:
        if (!s.server && s.flights >= 2 && (s.asked || s.ctx->id)) err = Err::TlsIdentity;
        break;
    default: break;
    }
    char words[240];
    win_words((DWORD)st, words, sizeof words);
    KV_INFO("net_tls", "TLS %s %s: %s (%s: %s)", s.server ? "from" : "to", s.who, os_error_text(err), where, words);
    return err;
}

// An alert in place of this end's next flight, for a peer refused: SChannel makes the record.
// Nothing, if it will not: the socket's close then ends the peer's handshake instead.
void send_alert(Session& s, DWORD alert) {
    s.out_at = s.out_len = 0; // the flight that would have gone, Finished among it
    SCHANNEL_ALERT_TOKEN t{SCHANNEL_ALERT, TLS1_ALERT_FATAL, alert};
    SecBuffer b{sizeof t, SECBUFFER_TOKEN, &t};
    SecBufferDesc d{SECBUFFER_VERSION, 1, &b};
    if (ApplyControlToken(&s.h, &d) != SEC_E_OK) return;
    SecBuffer ob{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc od{SECBUFFER_VERSION, 1, &ob};
    ULONG attrs = 0;
    if (s.server)
        AcceptSecurityContext((PCredHandle)&s.ctx->cred, &s.h, nullptr, ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM | ASC_REQ_EXTENDED_ERROR, 0, nullptr, &od, &attrs, nullptr);
    else
        InitializeSecurityContextW((PCredHandle)&s.ctx->cred, &s.h, nullptr, ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_EXTENDED_ERROR, 0, 0, nullptr, 0, nullptr, &od, &attrs, nullptr);
    if (ob.pvBuffer) {
        out_put(s, ob.pvBuffer, ob.cbBuffer);
        FreeContextBuffer(ob.pvBuffer);
    }
}

// Pins (T7): the SHA-256 of a SubjectPublicKeyInfo in the verified chain, leaf to root.
bool pinned(Session& s, PCCERT_CHAIN_CONTEXT chain) {
    u32 n = 0;
    for (DWORD i = 0; chain && i < chain->rgpChain[0]->cElement; ++i, ++n) {
        PCCERT_CONTEXT x = chain->rgpChain[0]->rgpElement[i]->pCertContext;
        BYTE* der = nullptr;
        DWORD len = 0;
        if (!CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, &x->pCertInfo->SubjectPublicKeyInfo, CRYPT_ENCODE_ALLOC_FLAG, nullptr, &der, &len))
            continue;
        u8 hash[32];
        sha256(der, len, hash);
        LocalFree(der);
        for (u32 k = 0; k + 32 <= s.ctx->pins.len; k += 32)
            if (!memcmp(hash, s.ctx->pins.data + k, 32)) return true;
    }
    KV_INFO("net_tls", "TLS %s %s: no key in its %u certificates is one of the %u pinned", s.server ? "from" : "to", s.who, n, s.ctx->pins.len / 32);
    return false;
}

// A chain's trust as an error: the time first, then anything else that leaves it untrusted.
i32 chain_error(DWORD status) {
    if (status & (CERT_TRUST_IS_NOT_TIME_VALID | CERT_TRUST_CTL_IS_NOT_TIME_VALID)) return Err::TlsExpired;
    DWORD ignored = CERT_TRUST_REVOCATION_STATUS_UNKNOWN | CERT_TRUST_IS_OFFLINE_REVOCATION; // Decided 3
    return status & ~ignored ? (i32)Err::TlsUntrusted : 0;
}

// The chain from `leaf`, the peer's certificates and the given intermediates (`extra`) to look in.
PCCERT_CHAIN_CONTEXT build_chain(HCERTCHAINENGINE engine, PCCERT_CONTEXT leaf, HCERTSTORE extra, bool server_auth) {
    static LPSTR kServer[] = {(LPSTR)szOID_PKIX_KP_SERVER_AUTH};
    static LPSTR kClient[] = {(LPSTR)szOID_PKIX_KP_CLIENT_AUTH};
    CERT_CHAIN_PARA para{};
    para.cbSize = sizeof para;
    para.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
    para.RequestedUsage.Usage.cUsageIdentifier = 1;
    para.RequestedUsage.Usage.rgpszUsageIdentifier = server_auth ? kServer : kClient;
    HCERTSTORE look = leaf->hCertStore;
    if (extra) {
        look = CertOpenStore(CERT_STORE_PROV_COLLECTION, 0, 0, 0, nullptr);
        if (!look) return nullptr;
        CertAddStoreToCollection(look, leaf->hCertStore, 0, 0);
        CertAddStoreToCollection(look, extra, 0, 0);
    }
    PCCERT_CHAIN_CONTEXT chain = nullptr;
    // No revocation flags (Decided 3), and nothing fetched: no AIA for a missing issuer.
    if (!CertGetCertificateChain(engine, leaf, nullptr, look, &para, CERT_CHAIN_CACHE_END_CERT | CERT_CHAIN_DISABLE_AIA, nullptr, &chain)) chain = nullptr;
    if (extra) CertCloseStore(look, 0);
    return chain;
}

// The peer's certificate, checked: the chain under the context's trust, the name (a client's),
// the pins. 0, or the error with a log line; *alert the TLS alert to send for it.
i32 check_peer(Session& s, DWORD* alert) {
    const Ctx& c = *s.ctx;
    *alert = TLS1_ALERT_BAD_CERTIFICATE;
    PCCERT_CONTEXT leaf = nullptr;
    SECURITY_STATUS st = QueryContextAttributesW(&s.h, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &leaf);
    if (st != SEC_E_OK || !leaf) {
        if (!s.server) { KV_INFO("net_tls", "TLS to %s: the server sent no certificate", s.who); *alert = TLS1_ALERT_HANDSHAKE_FAILURE; return Err::TlsProtocol; }
        KV_INFO("net_tls", "TLS from %s: no client certificate, and the listener requires one", s.who);
        *alert = TLS1_ALERT_BAD_CERTIFICATE; // not certificate_required (116): SChannel's client reads that as a malformed record, not a refusal
        return Err::TlsIdentity;
    }
    PCCERT_CHAIN_CONTEXT chain = nullptr;
    i32 err = 0;
    const char* under = "the system's roots";
    if (s.server || c.trust == NetTrust::Only) {
        chain = build_chain(c.only, leaf, c.extra, !s.server);
        under = "the given roots";
        err = chain ? chain_error(chain->TrustStatus.dwErrorStatus) : (i32)Err::TlsUntrusted;
    } else {
        chain = build_chain(HCCE_CURRENT_USER, leaf, c.extra, true);
        err = chain ? chain_error(chain->TrustStatus.dwErrorStatus) : (i32)Err::TlsUntrusted;
        if (err == Err::TlsUntrusted && c.trust == NetTrust::SystemAnd && c.only) {
            // No trusted root under the system's: under the given roots alone, then.
            PCCERT_CHAIN_CONTEXT again = build_chain(c.only, leaf, c.extra, true);
            if (again) {
                CertFreeCertificateChain(chain);
                chain = again;
                under = "the system's roots and the given";
                err = chain_error(chain->TrustStatus.dwErrorStatus);
            }
        }
    }
    DWORD status = chain ? chain->TrustStatus.dwErrorStatus : 0;
    if (!err && !s.server) {
        // The name: a host name against the certificate's DNS names, an address against its IP
        // entries; the SSL policy does both.
        wchar_t wname[256];
        widen(s.check_name, wname, 256);
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl{};
        ssl.cbSize = sizeof ssl;
        ssl.dwAuthType = AUTHTYPE_SERVER;
        ssl.pwszServerName = wname;
        ssl.fdwChecks = SECURITY_FLAG_IGNORE_REVOCATION | SECURITY_FLAG_IGNORE_UNKNOWN_CA; // the chain's trust is judged above
        CERT_CHAIN_POLICY_PARA pp{};
        pp.cbSize = sizeof pp;
        pp.pvExtraPolicyPara = &ssl;
        pp.dwFlags = CERT_CHAIN_POLICY_IGNORE_ALL_REV_UNKNOWN_FLAGS;
        CERT_CHAIN_POLICY_STATUS ps{};
        ps.cbSize = sizeof ps;
        if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &pp, &ps)) err = Err::TlsUntrusted;
        else if (ps.dwError == (DWORD)CERT_E_CN_NO_MATCH) err = Err::TlsName;
        else if (ps.dwError == (DWORD)CERT_E_EXPIRED) err = Err::TlsExpired;
        else if (ps.dwError) err = Err::TlsUntrusted;
        if (err) status = ps.dwError;
    }
    if (err) {
        u8 fp[32];
        char hex[65];
        sha256(leaf->pbCertEncoded, leaf->cbCertEncoded, fp);
        sha256_hex(fp, hex);
        char subject[200] = "";
        wchar_t ws[200];
        if (CertGetNameStringW(leaf, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, ws, 200))
            WideCharToMultiByte(CP_UTF8, 0, ws, -1, subject, sizeof subject, nullptr, nullptr);
        if (err == Err::TlsName) KV_INFO("net_tls", "TLS to %s: %s (wants %s; certificate %s, %.16s...)", s.who, os_error_text(err), s.check_name, subject, hex);
        else KV_INFO("net_tls", "TLS %s %s: %s (certificate %s, %.16s..., under %s; 0x%08lx)", s.server ? "from" : "to", s.who, os_error_text(err), subject, hex, under, (unsigned long)status);
        *alert = err == Err::TlsExpired ? TLS1_ALERT_CERTIFICATE_EXPIRED : err == Err::TlsUntrusted ? TLS1_ALERT_UNKNOWN_CA : TLS1_ALERT_BAD_CERTIFICATE;
    } else if (c.pins.len && !pinned(s, chain)) {
        err = Err::TlsPin;
    }
    if (chain) CertFreeCertificateChain(chain);
    CertFreeCertificateContext(leaf);
    return err;
}

// One call of the handshake: what has gathered in `in` (none at a client's first). The token
// goes to `out`; what SChannel did not take stays at the front of `in`.
// Whether a TLS 1.2 server's first flight, in plaintext, asks for a certificate: a
// CertificateRequest (handshake type 13) among its handshake records' messages. SChannel's
// client does not say when it sends none. In TLS 1.3 that request is encrypted, and a
// refusal comes on the stream after the handshake.
bool asks_certificate(const u8* p, u32 n) {
    u8 head[4];
    u32 have = 0, skip = 0;
    for (u32 at = 0; at + 5 <= n;) {
        if (p[at] != 22) return false; // past the plaintext handshake
        u32 len = (u32)p[at + 3] << 8 | p[at + 4];
        u32 got = at + 5 + len <= n ? len : n - at - 5;
        const u8* r = p + at + 5;
        for (u32 i = 0; i < got;) {
            if (skip) {
                u32 k = skip < got - i ? skip : got - i;
                skip -= k;
                i += k;
                continue;
            }
            head[have++] = r[i++];
            if (have == 4) {
                if (head[0] == 13) return true;
                skip = (u32)head[1] << 16 | (u32)head[2] << 8 | head[3];
                have = 0;
            }
        }
        at += 5 + len;
    }
    return false;
}

SECURITY_STATUS shake(Session& s) {
    const Ctx& c = *s.ctx;
    // The token, an empty buffer SChannel says what it did not take in (SECBUFFER_EXTRA), and
    // ALPN's list: a listener's every call, a client's first, which takes nothing else.
    SecBuffer ib[3] = {{s.in_len, SECBUFFER_TOKEN, s.in}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc id{SECBUFFER_VERSION, 2, ib};
    bool first = !s.have_h;
    bool client_first = first && !s.server;
    if (!s.server && s.flights == 1 && !s.asked) s.asked = asks_certificate(s.in, s.in_len);
    if (c.alpn_len && client_first) {
        ib[0] = {c.alpn_len, SECBUFFER_APPLICATION_PROTOCOLS, (void*)c.alpn};
        id.cBuffers = 1;
    } else if (c.alpn_len && s.server) {
        ib[2] = {c.alpn_len, SECBUFFER_APPLICATION_PROTOCOLS, (void*)c.alpn};
        id.cBuffers = 3;
    }
    SecBuffer ob[2] = {{0, SECBUFFER_TOKEN, nullptr}, {0, SECBUFFER_ALERT, nullptr}};
    SecBufferDesc od{SECBUFFER_VERSION, 2, ob};
    ULONG attrs = 0;
    SECURITY_STATUS st;
    if (s.server) {
        DWORD req = ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM | ASC_REQ_CONFIDENTIALITY | ASC_REQ_REPLAY_DETECT | ASC_REQ_SEQUENCE_DETECT | ASC_REQ_EXTENDED_ERROR;
        if (c.require_peer) req |= ASC_REQ_MUTUAL_AUTH;
        st = AcceptSecurityContext((PCredHandle)&c.cred, first ? nullptr : &s.h, &id, req, 0, first ? &s.h : nullptr, &od, &attrs, nullptr);
    } else {
        DWORD req = ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_CONFIDENTIALITY | ISC_REQ_REPLAY_DETECT | ISC_REQ_SEQUENCE_DETECT |
                    ISC_REQ_EXTENDED_ERROR | ISC_REQ_USE_SUPPLIED_CREDS | ISC_REQ_MANUAL_CRED_VALIDATION;
        st = InitializeSecurityContextW((PCredHandle)&c.cred, first ? nullptr : &s.h, s.target[0] ? s.target : nullptr, req, 0, 0,
                                        client_first ? (c.alpn_len ? &id : nullptr) : &id, 0, first ? &s.h : nullptr, &od, &attrs, nullptr);
    }
    if (first) s.have_h = SecIsValidHandle(&s.h) != 0;
    if (st != SEC_E_INCOMPLETE_MESSAGE && st != SEC_I_INCOMPLETE_CREDENTIALS && !client_first) {
        // What SChannel took: all of `in` but an extra buffer's bytes, which it left at the end.
        u32 extra = 0;
        for (const SecBuffer& b : ib)
            if (b.BufferType == SECBUFFER_EXTRA) extra = b.cbBuffer;
        if (extra && extra <= s.in_len) memmove(s.in, s.in + s.in_len - extra, extra);
        s.in_len = extra <= s.in_len ? extra : 0;
    }
    for (SecBuffer& b : ob) {
        if (b.pvBuffer && b.cbBuffer && (b.BufferType == SECBUFFER_TOKEN || b.BufferType == SECBUFFER_ALERT)) out_put(s, b.pvBuffer, b.cbBuffer);
        if (b.pvBuffer && b.cbBuffer && b.BufferType == SECBUFFER_TOKEN && !s.server && s.flights < 255) ++s.flights;
        if (b.pvBuffer) FreeContextBuffer(b.pvBuffer);
    }
    if (st == SEC_I_INCOMPLETE_CREDENTIALS && !s.server) s.asked = true;
    return st;
}

// Plaintext waiting into the holder's span.
void give_plain(Session& s, NetTlsIo& io) {
    u32 n = s.plain_len - s.plain_at;
    if (n > io.pin_cap - io.pin_made) n = io.pin_cap - io.pin_made;
    if (!n) return;
    memcpy(io.pin + io.pin_made, s.plain + s.plain_at, n);
    io.pin_made += n;
    s.plain_at += n;
    if (s.plain_at == s.plain_len) s.plain_at = s.plain_len = 0;
}

// One record out of `in`, when the plaintext before it is all given. 1: a record was
// decrypted (or a control record handled); 0: not a whole record yet; -1: *err.
int decrypt_one(Session& s, i32* err) {
    if (!s.in_len || s.plain_len || s.peer_closed) return 0;
    SecBuffer b[4] = {{s.in_len, SECBUFFER_DATA, s.in}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
    SecBufferDesc d{SECBUFFER_VERSION, 4, b};
    SECURITY_STATUS st = DecryptMessage(&s.h, &d, 0, nullptr);
    if (st == SEC_E_INCOMPLETE_MESSAGE) return 0;
    u32 extra = 0;
    u8* extra_at = nullptr;
    for (SecBuffer& x : b) {
        if (x.BufferType == SECBUFFER_DATA && x.cbBuffer && (st == SEC_E_OK || st == SEC_I_RENEGOTIATE)) { // the close's DATA is the record itself
            memcpy(s.plain, x.pvBuffer, x.cbBuffer); // never more than a record: kPlainCap holds it
            s.plain_len = x.cbBuffer;
            s.plain_at = 0;
        }
        if (x.BufferType == SECBUFFER_EXTRA && x.cbBuffer) { extra = x.cbBuffer; extra_at = (u8*)x.pvBuffer; }
    }
    if (st == SEC_E_OK || st == SEC_I_RENEGOTIATE || st == SEC_I_CONTEXT_EXPIRED) {
        if (extra) memmove(s.in, extra_at ? extra_at : s.in + s.in_len - extra, extra);
        s.in_len = extra;
    }
    if (st == SEC_E_OK) return 1;
    if (st == SEC_I_CONTEXT_EXPIRED) { s.peer_closed = true; return 1; } // the peer's close_notify
    if (st == SEC_I_RENEGOTIATE) {
        // TLS 1.3's post-handshake messages (a ticket, a key update): SChannel takes them
        // through the handshake's call, with what came after them.
        SECURITY_STATUS h = shake(s);
        if (h == SEC_E_OK || h == SEC_I_CONTINUE_NEEDED || h == SEC_E_INCOMPLETE_MESSAGE) return 1;
        *err = failed(s, h, "after the handshake");
        return -1;
    }
    *err = failed(s, st, "a record");
    return -1;
}

i32 step(void* p, NetTlsIo& io, u32* flags) {
    Session& s = *(Session*)p;
    i32 err = 0;
    if (s.failed) return Err::TlsProtocol;
    // Ciphertext in, while there is room to gather it; once a record's plaintext waits for the
    // holder, no more than about another record.
    u32 take = io.cin_len - io.cin_used;
    if (take > kInCap - s.in_len) take = kInCap - s.in_len;
    if (s.up && s.plain_len && s.in_len >= kInCap / 2) take = 0;
    if (take) {
        memcpy(s.in + s.in_len, io.cin + io.cin_used, take);
        s.in_len += take;
        io.cin_used += take;
    }
    if (!s.up) {
        bool moving = true;
        for (u32 calls = 0; moving && !s.up && !err && calls < 16; ++calls) {
            moving = false;
            if (s.server && !s.have_h && !s.in_len) break; // a listener waits for the ClientHello
            if (s.have_h && !s.in_len) break;
            u32 had = s.in_len;
            SECURITY_STATUS st = shake(s);
            if (st == SEC_I_INCOMPLETE_CREDENTIALS) { moving = true; continue; } // asked for a certificate this end has none for: on without one
            if (st == SEC_E_INCOMPLETE_MESSAGE) {
                if (s.in_len == kInCap) err = failed(s, st, "a handshake message past 40 KiB");
                break;
            }
            if (st == SEC_E_OK || st == SEC_I_CONTINUE_NEEDED) {
                // The peer's certificate, as soon as SChannel has it: checked before this end's
                // next flight goes, so a refusal is an alert in its place.
                if (!s.checked && !s.ctx->check_nothing && (!s.server || s.ctx->require_peer)) {
                    PCCERT_CONTEXT leaf = nullptr;
                    bool have = QueryContextAttributesW(&s.h, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &leaf) == SEC_E_OK && leaf;
                    if (leaf) CertFreeCertificateContext(leaf);
                    if (have || st == SEC_E_OK) {
                        s.checked = true;
                        DWORD alert = 0;
                        if ((err = check_peer(s, &alert))) { send_alert(s, alert); break; }
                    }
                }
                if (st == SEC_E_OK) {
                    s.up = true;
                    QueryContextAttributesW(&s.h, SECPKG_ATTR_STREAM_SIZES, &s.sizes);
                }
                moving = s.in_len != had || s.in_len;
                continue;
            }
            err = failed(s, st, "the handshake");
        }
    }
    if (s.up && !err) {
        // Plaintext for the holder: what waits, then a record at a time while it has room.
        for (;;) {
            give_plain(s, io);
            if (s.plain_len || io.pin_made == io.pin_cap && io.pin_cap) break;
            int r = decrypt_one(s, &err);
            if (r <= 0) break;
        }
        // The socket's end with no close_notify, once everything before it is given out.
        if (!err && !s.peer_closed && io.sock_end && io.cin_used == io.cin_len && !s.plain_len) {
            int r = 1;
            while (r == 1 && !s.peer_closed && !s.plain_len) r = decrypt_one(s, &err);
            if (!err && !s.peer_closed && !s.plain_len) {
                KV_INFO("net_tls", "TLS %s %s: the connection ended without TLS's close", s.server ? "from" : "to", s.who);
                err = Err::TlsTruncated;
            }
        }
        // The holder's plaintext out, a record at a time, while `out` has none waiting.
        const u32 max = s.sizes.cbMaximumMessage ? s.sizes.cbMaximumMessage : 16384;
        while (!err && !s.shut_done && io.pout_used < io.pout_len && s.out_len - s.out_at < io.cout_cap) {
            u32 n = io.pout_len - io.pout_used;
            if (n > max) n = max;
            u32 need = s.sizes.cbHeader + n + s.sizes.cbTrailer;
            if (s.out_at && s.out_at == s.out_len) s.out_at = s.out_len = 0;
            if (s.out_len + need > s.out_cap) {
                if (s.out_at) { memmove(s.out, s.out + s.out_at, s.out_len - s.out_at); s.out_len -= s.out_at; s.out_at = 0; }
                if (s.out_len + need > s.out_cap) break;
            }
            u8* rec = s.out + s.out_len;
            memcpy(rec + s.sizes.cbHeader, io.pout + io.pout_used, n);
            SecBuffer b[4] = {{s.sizes.cbHeader, SECBUFFER_STREAM_HEADER, rec}, {n, SECBUFFER_DATA, rec + s.sizes.cbHeader},
                              {s.sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, rec + s.sizes.cbHeader + n}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc d{SECBUFFER_VERSION, 4, b};
            SECURITY_STATUS st = EncryptMessage(&s.h, 0, &d, 0);
            if (st != SEC_E_OK) { err = failed(s, st, "a record out"); break; }
            s.out_len += b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer;
            io.pout_used += n;
        }
        if (!err && io.shut && !s.shut_done && io.pout_used == io.pout_len) {
            // close_notify: SChannel's shutdown token, then the call that makes the record. The
            // peer's is not waited for.
            DWORD kind = SCHANNEL_SHUTDOWN;
            SecBuffer b{sizeof kind, SECBUFFER_TOKEN, &kind};
            SecBufferDesc d{SECBUFFER_VERSION, 1, &b};
            if (ApplyControlToken(&s.h, &d) == SEC_E_OK) {
                u32 keep = s.in_len;
                s.in_len = 0; // the call takes no input here
                SecBuffer ob{0, SECBUFFER_TOKEN, nullptr};
                SecBufferDesc od{SECBUFFER_VERSION, 1, &ob};
                ULONG attrs = 0;
                (void)(s.server
                    ? AcceptSecurityContext((PCredHandle)&s.ctx->cred, &s.h, nullptr, ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM, 0, nullptr, &od, &attrs, nullptr)
                    : InitializeSecurityContextW((PCredHandle)&s.ctx->cred, &s.h, nullptr, ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM, 0, 0, nullptr, 0, nullptr, &od, &attrs, nullptr));
                if (ob.pvBuffer) { out_put(s, ob.pvBuffer, ob.cbBuffer); FreeContextBuffer(ob.pvBuffer); }
                s.in_len = keep;
            }
            s.shut_done = true;
        }
    }
    // Ciphertext out, an alert before an error included.
    u32 n = s.out_len - s.out_at;
    if (n > io.cout_cap - io.cout_made) n = io.cout_cap - io.cout_made;
    if (n) {
        memcpy(io.cout + io.cout_made, s.out + s.out_at, n);
        io.cout_made += n;
        s.out_at += n;
        if (s.out_at == s.out_len) s.out_at = s.out_len = 0;
    }
    if (s.up) *flags |= kNetTlsUp;
    if (s.shut_done && !s.shut_said && s.out_len == s.out_at) { s.shut_said = true; *flags |= kNetTlsShutSent; }
    if (s.peer_closed && !s.end_said && !s.plain_len) { s.end_said = true; *flags |= kNetTlsPeerEnd; }
    if (err) s.failed = true;
    return err;
}

void info(void* p, NetConnInfo* out) {
    Session& s = *(Session*)p;
    SecPkgContext_ConnectionInfo ci{};
    if (QueryContextAttributesW(&s.h, SECPKG_ATTR_CONNECTION_INFO, &ci) == SEC_E_OK) {
        if (ci.dwProtocol & SP_PROT_TLS1_3) out->tls_version = 0x0304;
        else if (ci.dwProtocol & SP_PROT_TLS1_2) out->tls_version = 0x0303;
    }
    SecPkgContext_CipherInfo cipher{};
    if (QueryContextAttributesW(&s.h, SECPKG_ATTR_CIPHER_INFO, &cipher) == SEC_E_OK)
        WideCharToMultiByte(CP_UTF8, 0, cipher.szCipherSuite, -1, out->cipher, sizeof out->cipher, nullptr, nullptr);
    SecPkgContext_ApplicationProtocol ap{};
    if (QueryContextAttributesW(&s.h, SECPKG_ATTR_APPLICATION_PROTOCOL, &ap) == SEC_E_OK &&
        ap.ProtoNegoStatus == SecApplicationProtocolNegotiationStatus_Success && ap.ProtocolIdSize < sizeof out->alpn) {
        memcpy(out->alpn, ap.ProtocolId, ap.ProtocolIdSize);
        out->alpn[ap.ProtocolIdSize] = 0;
    }
    PCCERT_CONTEXT leaf = nullptr;
    if (QueryContextAttributesW(&s.h, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &leaf) == SEC_E_OK && leaf) {
        sha256(leaf->pbCertEncoded, leaf->cbCertEncoded, out->peer_sha256);
        CertFreeCertificateContext(leaf);
    }
}

void end(void* p) {
    Session* s = (Session*)p;
    if (s->have_h) DeleteSecurityContext(&s->h);
    mem_free(s->in);
    mem_free(s->plain);
    mem_free(s->out);
    mem_free(s);
}

void describe(char* out, u32 cap) {
    char os[64];
    os_build(os, sizeof os);
    format(out, cap, "SChannel, %s%s; the system's roots: the user's and the machine's stores", os, tls13_off() ? " (TLS 1.3 off: KV_NET_TLS13=0)" : "");
}

constinit const NetTlsBackend k_schannel = {"schannel", ctx_make, ctx_free, begin, step, info, end, describe};

} // namespace

const NetTlsBackend* net_tls_os() { return &k_schannel; }

void net_tls_library_names(const char*, const char*) {} // SChannel is the OS's: nothing to name

} // namespace kv
#endif
