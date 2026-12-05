// Korvid net_tls: OpenSSL 3, found with dlopen at the first TLS context and never linked
// (docs/design/net.md, TLS; net slice 3 M2). platform links nothing for it, and a program that
// makes no TLS connection never maps it. No OpenSSL header is needed to build: the calls
// used are declared here, and the few constants behind OpenSSL's macros are written out
// (3.x keeps them as ABI).
//
// The filter is OpenSSL with two memory BIOs: net's ciphertext from the socket is written
// into one, what OpenSSL sends is read out of the other, and OpenSSL never touches a socket.
// Backpressure holds because neither BIO is filled past about a record: `cin` stays in net's
// buffer while the read BIO holds kFeed, and the holder's plaintext stays in its ring while
// the write BIO holds what `cout` can take.
#if !defined(__ANDROID__)
#include "korvid/net_tls/module.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/sha256.h"
#include "korvid/core/time.h"
#include "korvid/platform/io.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <new>
#include <string.h>
#include <sys/stat.h>

namespace kv {

namespace {

// ---- What is called, by pointer ---------------------------------------------------------------

struct SSL_CTX; struct SSL; struct SSL_METHOD; struct SSL_CIPHER; struct BIO; struct BIO_METHOD;
struct X509; struct X509_STORE; struct X509_VERIFY_PARAM; struct EVP_PKEY; struct PKCS12; struct X509_PUBKEY;
struct OPENSSL_STACK;

constexpr int  kSslVerifyNone = 0, kSslVerifyPeer = 1;
constexpr int  kSslErrorWantRead = 2, kSslErrorWantWrite = 3, kSslErrorZeroReturn = 6, kSslErrorSsl = 1, kSslErrorSyscall = 5;
constexpr int  kCtrlSetMinProto = 123;    // SSL_CTX_set_min_proto_version
constexpr int  kCtrlChainCert = 89;       // SSL_CTX_add1_chain_cert (larg 1)
constexpr int  kCtrlSetTlsextHostname = 55; // SSL_set_tlsext_host_name (larg 0: a host name)
constexpr long kTls12 = 0x0303;

#define KV_OSSL_CALLS(X) \
    X(ssl, const SSL_METHOD*, TLS_client_method, (void)) \
    X(ssl, const SSL_METHOD*, TLS_server_method, (void)) \
    X(ssl, SSL_CTX*, SSL_CTX_new, (const SSL_METHOD*)) \
    X(ssl, void, SSL_CTX_free, (SSL_CTX*)) \
    X(ssl, long, SSL_CTX_ctrl, (SSL_CTX*, int, long, void*)) \
    X(ssl, int, SSL_CTX_set_default_verify_paths, (SSL_CTX*)) \
    X(ssl, int, SSL_CTX_load_verify_locations, (SSL_CTX*, const char*, const char*)) \
    X(ssl, X509_STORE*, SSL_CTX_get_cert_store, (const SSL_CTX*)) \
    X(ssl, void, SSL_CTX_set_cert_store, (SSL_CTX*, X509_STORE*)) \
    X(ssl, void, SSL_CTX_set_verify, (SSL_CTX*, int, void*)) \
    X(ssl, int, SSL_CTX_use_certificate, (SSL_CTX*, X509*)) \
    X(ssl, int, SSL_CTX_use_PrivateKey, (SSL_CTX*, EVP_PKEY*)) \
    X(ssl, int, SSL_CTX_check_private_key, (const SSL_CTX*)) \
    X(ssl, SSL*, SSL_new, (SSL_CTX*)) \
    X(ssl, void, SSL_free, (SSL*)) \
    X(ssl, void, SSL_set_bio, (SSL*, BIO*, BIO*)) \
    X(ssl, void, SSL_set_connect_state, (SSL*)) \
    X(ssl, void, SSL_set_accept_state, (SSL*)) \
    X(ssl, long, SSL_ctrl, (SSL*, int, long, void*)) \
    X(ssl, int, SSL_set1_host, (SSL*, const char*)) \
    X(ssl, X509_VERIFY_PARAM*, SSL_get0_param, (SSL*)) \
    X(ssl, void, SSL_set_verify, (SSL*, int, void*)) \
    X(ssl, int, SSL_do_handshake, (SSL*)) \
    X(ssl, int, SSL_read_ex, (SSL*, void*, size_t, size_t*)) \
    X(ssl, int, SSL_write_ex, (SSL*, const void*, size_t, size_t*)) \
    X(ssl, int, SSL_shutdown, (SSL*)) \
    X(ssl, int, SSL_get_error, (const SSL*, int)) \
    X(ssl, int, SSL_pending, (const SSL*)) \
    X(ssl, long, SSL_get_verify_result, (const SSL*)) \
    X(ssl, int, SSL_version, (const SSL*)) \
    X(ssl, const SSL_CIPHER*, SSL_get_current_cipher, (const SSL*)) \
    X(ssl, const char*, SSL_CIPHER_get_name, (const SSL_CIPHER*)) \
    X(ssl, X509*, SSL_get1_peer_certificate, (const SSL*)) \
    X(crypto, const char*, OpenSSL_version, (int)) \
    X(crypto, const BIO_METHOD*, BIO_s_mem, (void)) \
    X(crypto, BIO*, BIO_new, (const BIO_METHOD*)) \
    X(crypto, BIO*, BIO_new_mem_buf, (const void*, int)) \
    X(crypto, int, BIO_free, (BIO*)) \
    X(crypto, int, BIO_read, (BIO*, void*, int)) \
    X(crypto, int, BIO_write, (BIO*, const void*, int)) \
    X(crypto, size_t, BIO_ctrl_pending, (BIO*)) \
    X(crypto, X509*, PEM_read_bio_X509, (BIO*, X509**, void*, void*)) \
    X(crypto, void, X509_free, (X509*)) \
    X(crypto, int, i2d_X509, (X509*, unsigned char**)) \
    X(crypto, X509_STORE*, X509_STORE_new, (void)) \
    X(crypto, int, X509_STORE_add_cert, (X509_STORE*, X509*)) \
    X(crypto, int, X509_VERIFY_PARAM_set1_ip_asc, (X509_VERIFY_PARAM*, const char*)) \
    X(crypto, const char*, X509_verify_cert_error_string, (long)) \
    X(crypto, const char*, X509_get_default_cert_file, (void)) \
    X(crypto, const char*, X509_get_default_cert_dir, (void)) \
    X(crypto, const char*, X509_get_default_cert_file_env, (void)) \
    X(crypto, const char*, X509_get_default_cert_dir_env, (void)) \
    X(crypto, PKCS12*, d2i_PKCS12, (PKCS12**, const unsigned char**, long)) \
    X(crypto, int, PKCS12_parse, (PKCS12*, const char*, EVP_PKEY**, X509**, OPENSSL_STACK**)) \
    X(crypto, void, PKCS12_free, (PKCS12*)) \
    X(crypto, void, EVP_PKEY_free, (EVP_PKEY*)) \
    X(crypto, int, OPENSSL_sk_num, (const OPENSSL_STACK*)) \
    X(crypto, void*, OPENSSL_sk_value, (const OPENSSL_STACK*, int)) \
    X(crypto, void, OPENSSL_sk_free, (OPENSSL_STACK*)) \
    X(crypto, unsigned long, ERR_get_error, (void)) \
    X(crypto, void, ERR_error_string_n, (unsigned long, char*, size_t)) \
    X(crypto, void, ERR_clear_error, (void))

struct Ossl {
#define X(lib, ret, name, args) ret (*name) args;
    KV_OSSL_CALLS(X)
#undef X
    void* ssl_lib;
    void* crypto_lib;
    char  version[64];
};

Ossl        g_ossl;
u32         g_state = 0;  // atomic: 0 not loaded, 1 loaded; the lock is g_loading
u32         g_loading = 0;
const char* g_ssl_name = "libssl.so.3";
const char* g_crypto_name = "libcrypto.so.3";

// The library and every call, once; again at the next context if it failed (a test renames
// it away and back). 0, or Err::NoTls with a log line naming what was missing.
i32 load() {
    if (atomic_load(&g_state, MO_ACQUIRE)) return 0;
    while (atomic_exchange(&g_loading, 1u, MO_ACQUIRE)) time_sleep(0.0005);
    i32 err = 0;
    if (!atomic_load(&g_state, MO_RELAXED)) {
        io_blocking_meant(true); // a file read, once: allowed on the net thread
        Ossl o{};
        o.crypto_lib = dlopen(g_crypto_name, RTLD_NOW | RTLD_LOCAL);
        o.ssl_lib = o.crypto_lib ? dlopen(g_ssl_name, RTLD_NOW | RTLD_LOCAL) : nullptr;
        io_blocking_meant(false);
        if (!o.ssl_lib) {
            KV_WARN("net_tls", "TLS needs OpenSSL 3, and %s would not load (%s): install the distribution's OpenSSL 3 package",
                    o.crypto_lib ? g_ssl_name : g_crypto_name, dlerror());
            err = Err::NoTls;
        }
        const char* missing = nullptr;
#define X(lib, ret, name, args) \
        if (!err && !missing && !(o.name = (ret (*) args)dlsym(o.lib##_lib, #name))) missing = #name;
        KV_OSSL_CALLS(X)
#undef X
        if (!err && missing) {
            KV_WARN("net_tls", "%s has no %s: TLS needs OpenSSL 3", g_ssl_name, missing);
            err = Err::NoTls;
        }
        if (err) {
            if (o.ssl_lib) dlclose(o.ssl_lib);
            if (o.crypto_lib) dlclose(o.crypto_lib);
        } else {
            format(o.version, sizeof o.version, "%s", o.OpenSSL_version(0)); // "OpenSSL 3.5.5 27 Jan 2026"
            g_ossl = o;
            KV_INFO("net_tls", "TLS by %s (%s)", g_ossl.version, g_ssl_name);
            atomic_store(&g_state, 1u, MO_RELEASE);
        }
    }
    atomic_store(&g_loading, 0u, MO_RELEASE);
    return err;
}

// OpenSSL's own words for what went wrong last on this thread, for a log line.
void ossl_words(char* out, u32 cap) {
    unsigned long e = g_ossl.ERR_get_error(), last = 0;
    while (e) { last = e; e = g_ossl.ERR_get_error(); }
    if (last) g_ossl.ERR_error_string_n(last, out, cap);
    else format(out, cap, "no detail");
}

// ---- Contexts ----------------------------------------------------------------------------

struct Ctx {
    SSL_CTX* ctx;
    bool     server;
    bool     check_nothing; // NetTrust::None (dev and debug): no verification, a warning a connection
};

bool exists(const char* path, bool dir) {
    struct stat st;
    return path && *path && stat(path, &st) == 0 && (dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}

// The system's roots (Decided 5): OpenSSL's own paths, or the environment's, when they are
// there; else the bundles the distributions use, the first that is. Said once.
bool system_roots(SSL_CTX* ctx) {
    static u32 said = 0;
    const Ossl& o = g_ossl;
    const char* env_file = getenv(o.X509_get_default_cert_file_env());
    const char* env_dir = getenv(o.X509_get_default_cert_dir_env());
    const char* file = env_file ? env_file : o.X509_get_default_cert_file();
    const char* dir = env_dir ? env_dir : o.X509_get_default_cert_dir();
    if (exists(file, false) || exists(dir, true)) {
        if (!atomic_exchange(&said, 1u, MO_RELAXED))
            KV_INFO("net_tls", "the system's roots: %s%s%s", exists(file, false) ? file : "", exists(file, false) && exists(dir, true) ? " and " : "",
                    exists(dir, true) ? dir : "");
        return o.SSL_CTX_set_default_verify_paths(ctx) == 1;
    }
    static const char* const kBundles[] = {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                           "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"};
    for (const char* b : kBundles) {
        if (!exists(b, false)) continue;
        if (!atomic_exchange(&said, 1u, MO_RELAXED))
            KV_INFO("net_tls", "the system's roots: %s (OpenSSL's own, %s, is not there)", b, file ? file : "none");
        return o.SSL_CTX_load_verify_locations(ctx, b, nullptr) == 1;
    }
    KV_WARN("net_tls", "no system roots found (looked in %s, %s and the distributions' bundles): only a NetTls's own roots can be trusted",
            file ? file : "-", dir ? dir : "-");
    return true; // a connection that needs them fails TlsUntrusted, and says why
}

// PEM certificates into a store. False (and *err) when there is none or one does not parse.
bool add_roots(X509_STORE* store, Span<const u8> pem, i32* err) {
    const Ossl& o = g_ossl;
    BIO* b = o.BIO_new_mem_buf(pem.data, (int)pem.len);
    u32 n = 0;
    for (;;) {
        X509* x = o.PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
        if (!x) break;
        o.X509_STORE_add_cert(store, x);
        o.X509_free(x);
        ++n;
    }
    o.BIO_free(b);
    o.ERR_clear_error(); // the read past the last one
    if (!n) {
        KV_WARN("net_tls", "NetTls roots: no PEM certificate in %u bytes", pem.len);
        *err = Err::Malformed;
        return false;
    }
    return true;
}

// The identity: a PKCS#12 blob's key, certificate and chain, into the context.
bool use_identity(SSL_CTX* ctx, const NetIdentity& id, i32* err) {
    const Ossl& o = g_ossl;
    if (id.stored) {
        KV_WARN("net_tls", "NetIdentity::stored names one the OS holds, and Linux holds none: give a PKCS#12 blob");
        *err = Err::NotSupported;
        return false;
    }
    const unsigned char* p = id.pkcs12.data;
    PKCS12* p12 = o.d2i_PKCS12(nullptr, &p, (long)id.pkcs12.len);
    EVP_PKEY* key = nullptr;
    X509* cert = nullptr;
    OPENSSL_STACK* chain = nullptr;
    bool ok = p12 && o.PKCS12_parse(p12, id.password ? id.password : "", &key, &cert, &chain) == 1 && key && cert;
    if (!ok) {
        char why[160];
        ossl_words(why, sizeof why);
        KV_WARN("net_tls", "NetIdentity: not a PKCS#12 blob this password opens (%s)", why);
        *err = Err::Malformed;
    } else if (o.SSL_CTX_use_certificate(ctx, cert) != 1 || o.SSL_CTX_use_PrivateKey(ctx, key) != 1 || o.SSL_CTX_check_private_key(ctx) != 1) {
        char why[160];
        ossl_words(why, sizeof why);
        KV_WARN("net_tls", "NetIdentity: the certificate and key would not go together (%s)", why);
        *err = Err::Malformed;
        ok = false;
    } else if (chain) {
        for (int i = 0; i < o.OPENSSL_sk_num(chain); ++i) o.SSL_CTX_ctrl(ctx, kCtrlChainCert, 1, o.OPENSSL_sk_value(chain, i));
    }
    if (chain) {
        for (int i = 0; i < o.OPENSSL_sk_num(chain); ++i) o.X509_free((X509*)o.OPENSSL_sk_value(chain, i));
        o.OPENSSL_sk_free(chain);
    }
    if (cert) o.X509_free(cert);
    if (key) o.EVP_PKEY_free(key);
    if (p12) o.PKCS12_free(p12);
    return ok;
}

void* ctx_make(const NetTls& tls, bool server, i32* err) {
    if ((*err = load())) return nullptr;
    const Ossl& o = g_ossl;
    o.ERR_clear_error();
    // What milestone 3 brings, refused until then rather than ignored.
    const char* later = tls.pins.len ? "pins" : tls.require_peer ? "require_peer" : tls.alpn ? "alpn"
                      : (!server && (tls.identity.pkcs12.len || tls.identity.stored)) ? "a client's identity" : nullptr;
    if (later) {
        KV_WARN("net_tls", "NetTls: %s is not built yet (net slice 3, milestone 3)", later);
        *err = Err::NotSupported;
        return nullptr;
    }
    if (server && !tls.identity.pkcs12.len && !tls.identity.stored) {
        KV_WARN("net_tls", "a TLS listener needs an identity (NetTls::identity): its certificate and key");
        *err = Err::Invalid;
        return nullptr;
    }
    SSL_CTX* ctx = o.SSL_CTX_new(server ? o.TLS_server_method() : o.TLS_client_method());
    if (!ctx) { *err = Err::NoMemory; return nullptr; }
    bool ok = o.SSL_CTX_ctrl(ctx, kCtrlSetMinProto, kTls12, nullptr) == 1; // 1.2 the floor; nothing lowers it
    bool check_nothing = false;
#if KV_DEV
    check_nothing = tls.trust == NetTrust::None;
#endif
    if (ok && !server && !check_nothing) {
        if (tls.trust == NetTrust::Only) {
            X509_STORE* store = o.X509_STORE_new();
            o.SSL_CTX_set_cert_store(ctx, store); // the context's now
            ok = tls.roots.len ? add_roots(store, tls.roots, err) : false;
            if (!tls.roots.len) { KV_WARN("net_tls", "NetTrust::Only with no roots trusts nothing"); *err = Err::Invalid; }
        } else {
            ok = system_roots(ctx);
            if (ok && tls.trust == NetTrust::SystemAnd)
                ok = tls.roots.len ? add_roots(o.SSL_CTX_get_cert_store(ctx), tls.roots, err) : true;
        }
        o.SSL_CTX_set_verify(ctx, kSslVerifyPeer, nullptr);
    }
    if (ok && server) ok = use_identity(ctx, tls.identity, err);
    if (!ok) {
        if (!*err) *err = Err::Invalid;
        o.SSL_CTX_free(ctx);
        return nullptr;
    }
    Ctx* c = new (mem_alloc(sizeof(Ctx))) Ctx{ctx, server, check_nothing};
    return c;
}

void ctx_free(void* p) {
    Ctx* c = (Ctx*)p;
    g_ossl.SSL_CTX_free(c->ctx);
    mem_free(c);
}

// ---- Sessions ----------------------------------------------------------------------------

// The read BIO is fed while it holds less than this: more than TLS's largest record
// (18,437 bytes in 1.2), or a record that does not fit would wait for bytes never fed.
constexpr size_t kFeed = 20 * 1024;

struct Session {
    SSL* ssl;
    BIO* rb;            // ciphertext in: net's `cin`
    BIO* wb;            // ciphertext out: to net's `cout`
    bool server, up, peer_closed, end_said, shut_called, shut_said, read_wanted;
    char who[300];      // for log lines: the name, or the address
};

void* begin(void* ctx, const char* name, const NetAddr& peer, bool server, i32* err) {
    const Ossl& o = g_ossl;
    Ctx& c = *(Ctx*)ctx;
    o.ERR_clear_error();
    SSL* ssl = o.SSL_new(c.ctx);
    BIO* rb = o.BIO_new(o.BIO_s_mem());
    BIO* wb = o.BIO_new(o.BIO_s_mem());
    if (!ssl || !rb || !wb) {
        if (ssl) o.SSL_free(ssl);
        if (rb) o.BIO_free(rb);
        if (wb) o.BIO_free(wb);
        *err = Err::NoMemory;
        return nullptr;
    }
    o.SSL_set_bio(ssl, rb, wb); // the SSL's now
    Session* s = new (mem_alloc(sizeof(Session))) Session{};
    s->ssl = ssl;
    s->rb = rb;
    s->wb = wb;
    s->server = server;
    char addr[kNetAddrText];
    net_addr_format(peer, addr, sizeof addr);
    format(s->who, sizeof s->who, "%s", name ? name : addr);
    if (server) {
        o.SSL_set_accept_state(ssl);
        return s;
    }
    o.SSL_set_connect_state(ssl);
    if (c.check_nothing) {
        KV_WARN("net_tls", "TLS to %s: NetTrust::None, nothing is checked (dev and debug only)", s->who);
        o.SSL_set_verify(ssl, kSslVerifyNone, nullptr);
        return s;
    }
    // The name is always checked: a host name against the certificate's names, sent as SNI;
    // an address against its IP entries, and no SNI (RFC 6066 has none for an address).
    NetAddr literal;
    char bare[kNetAddrText];
    bool ok;
    if (name && !net_addr_parse(name, &literal)) {
        ok = o.SSL_ctrl(ssl, kCtrlSetTlsextHostname, 0, (void*)name) == 1 && o.SSL_set1_host(ssl, name) == 1;
    } else {
        net_addr_format(name ? literal : peer, bare, sizeof bare, false);
        ok = o.X509_VERIFY_PARAM_set1_ip_asc(o.SSL_get0_param(ssl), bare) == 1;
    }
    if (!ok) {
        KV_WARN("net_tls", "TLS to %s: the name to check would not take", s->who);
        o.SSL_free(ssl);
        mem_free(s);
        *err = Err::Invalid;
        return nullptr;
    }
    return s;
}

// A failure, by name, with OpenSSL's words in a log line.
i32 failed(Session& s, int code) {
    const Ossl& o = g_ossl;
    char words[200];
    long v = s.server ? 0 : o.SSL_get_verify_result(s.ssl);
    i32 err = Err::TlsProtocol;
    if (v) {
        // X509_V_ERR_*: the certificate's checks, a client's.
        switch (v) {
        case 9: case 10: case 13: case 14: err = Err::TlsExpired; break; // not yet valid, expired, and their bad fields
        case 62: case 63: case 64: err = Err::TlsName; break;            // host, email, IP mismatch
        default: err = Err::TlsUntrusted; break;                         // no issuer, self-signed, untrusted, bad signature...
        }
        format(words, sizeof words, "%s", o.X509_verify_cert_error_string(v));
        o.ERR_clear_error();
    } else {
        unsigned long e = 0, last = 0;
        while ((e = o.ERR_get_error())) last = e;
        int reason = (int)(last & 0x7FFFFF);
        // The peer's alert about this end's certificate (alert + 1000): bad, unsupported,
        // revoked, expired, unknown, unknown CA, access denied, certificate required.
        if (reason == 1042 || reason == 1043 || reason == 1044 || reason == 1045 || reason == 1046 || reason == 1048 ||
            reason == 1049 || reason == 1116) err = Err::TlsIdentity;
        if (last) o.ERR_error_string_n(last, words, sizeof words);
        else format(words, sizeof words, "%s", code == kSslErrorSyscall ? "the connection ended" : "no detail");
    }
    KV_INFO("net_tls", "TLS %s %s: %s (%s)", s.server ? "from" : "to", s.who, os_error_text(err), words);
    return err;
}

i32 step(void* p, NetTlsIo& io, u32* flags) {
    Session& s = *(Session*)p;
    const Ossl& o = g_ossl;
    o.ERR_clear_error();
    // Ciphertext in, about a record's worth beyond what OpenSSL has taken.
    while (io.cin_used < io.cin_len) {
        size_t held = o.BIO_ctrl_pending(s.rb);
        if (held >= kFeed) break;
        u32 n = io.cin_len - io.cin_used;
        if (n > kFeed - held) n = (u32)(kFeed - held);
        int w = o.BIO_write(s.rb, io.cin + io.cin_used, (int)n);
        if (w <= 0) break;
        io.cin_used += (u32)w;
    }
    i32 err = 0;
    if (!s.up) {
        int r = o.SSL_do_handshake(s.ssl);
        if (r == 1) s.up = true;
        else {
            int e = o.SSL_get_error(s.ssl, r);
            if (e != kSslErrorWantRead && e != kSslErrorWantWrite) err = failed(s, e);
        }
    }
    if (s.up && !err) {
        // Plaintext for the holder, while it has room.
        s.read_wanted = false;
        while (!s.peer_closed && io.pin_made < io.pin_cap) {
            size_t n = 0;
            if (o.SSL_read_ex(s.ssl, io.pin + io.pin_made, io.pin_cap - io.pin_made, &n) == 1) { io.pin_made += (u32)n; continue; }
            int e = o.SSL_get_error(s.ssl, 0);
            if (e == kSslErrorZeroReturn) { s.peer_closed = true; break; }
            if (e == kSslErrorWantRead) { s.read_wanted = true; break; }
            if (e == kSslErrorWantWrite) break;
            err = failed(s, e);
            break;
        }
        // The socket's end with no close_notify, once everything before it is given out.
        if (!err && !s.peer_closed && io.sock_end && s.read_wanted && io.cin_used == io.cin_len && o.BIO_ctrl_pending(s.rb) == 0) {
            KV_INFO("net_tls", "TLS %s %s: the connection ended without TLS's close", s.server ? "from" : "to", s.who);
            err = Err::TlsTruncated;
        }
        // The holder's plaintext out, while the write BIO has no more than `cout` can take.
        while (!err && !s.shut_called && io.pout_used < io.pout_len && o.BIO_ctrl_pending(s.wb) < io.cout_cap) {
            u32 n = io.pout_len - io.pout_used;
            if (n > 16384) n = 16384;
            size_t done = 0;
            if (o.SSL_write_ex(s.ssl, io.pout + io.pout_used, n, &done) == 1) { io.pout_used += (u32)done; continue; }
            int e = o.SSL_get_error(s.ssl, 0);
            if (e != kSslErrorWantRead && e != kSslErrorWantWrite) err = failed(s, e);
            break;
        }
        if (!err && io.shut && !s.shut_called && io.pout_used == io.pout_len) {
            o.SSL_shutdown(s.ssl); // close_notify into the write BIO; the peer's is not waited for
            s.shut_called = true;
        }
    }
    // Ciphertext out, an alert before an error included.
    while (io.cout_made < io.cout_cap && o.BIO_ctrl_pending(s.wb)) {
        int n = o.BIO_read(s.wb, io.cout + io.cout_made, (int)(io.cout_cap - io.cout_made));
        if (n <= 0) break;
        io.cout_made += (u32)n;
    }
    if (s.up) *flags |= kNetTlsUp;
    if (s.shut_called && !s.shut_said && o.BIO_ctrl_pending(s.wb) == 0) { s.shut_said = true; *flags |= kNetTlsShutSent; }
    if (s.peer_closed && !s.end_said) { s.end_said = true; *flags |= kNetTlsPeerEnd; }
    return err;
}

void info(void* p, NetConnInfo* out) {
    Session& s = *(Session*)p;
    const Ossl& o = g_ossl;
    out->tls_version = (u16)o.SSL_version(s.ssl);
    const SSL_CIPHER* c = o.SSL_get_current_cipher(s.ssl);
    format(out->cipher, sizeof out->cipher, "%s", c ? o.SSL_CIPHER_get_name(c) : "");
    if (X509* x = o.SSL_get1_peer_certificate(s.ssl)) {
        unsigned char* der = nullptr;
        int n = o.i2d_X509(x, nullptr);
        if (n > 0 && (der = (unsigned char*)mem_alloc((usize)n))) {
            unsigned char* q = der;
            o.i2d_X509(x, &q);
            sha256(der, (usize)n, out->peer_sha256);
            mem_free(der);
        }
        o.X509_free(x);
    }
}

void end(void* p) {
    Session* s = (Session*)p;
    g_ossl.SSL_free(s->ssl); // and both BIOs
    mem_free(s);
}

constinit const NetTlsBackend k_openssl = {"openssl", ctx_make, ctx_free, begin, step, info, end};

} // namespace

const NetTlsBackend* net_tls_os() { return &k_openssl; }

void net_tls_library_names(const char* ssl, const char* crypto) {
    g_ssl_name = ssl ? ssl : "libssl.so.3";
    g_crypto_name = crypto ? crypto : "libcrypto.so.3";
}

} // namespace kv
#endif
