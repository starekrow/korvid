// Korvid net_tls: Network.framework on macOS and iOS (net slice 5). Apple's TLS cannot be
// handed a socket, as OpenSSL's BIOs and SChannel's buffers can: an nw_connection makes its
// own TCP connection, and an nw_listener its own listener. So this backend owns the
// connection (tls_backend.h, `owns`): net looks the name up and filters it, then asks `open`
// for the connection to one address; a listener is `listen`, its connections `accept`.
//
// Network.framework calls back on a dispatch queue of its own (one, serial, for every
// connection here). Those callbacks only fill a session's buffers and state under its lock
// and say `wake`; net steps the session on its own thread, where plaintext moves between
// those buffers and the holder's rings. A session is reference-counted: net's reference
// (until `end`), the state handler's (until the connection says it is cancelled), and one for
// each receive and send under way.
//
// The peer is checked by the engine itself, in the verify block, with Security's trust
// (SecTrust): the caller's roots as the anchors (Only, SystemAnd, a listener's roots for a
// client's certificate), the SSL policy for the name (a host name, or an address against its
// IP entries), pins over the verified chain. What failed is kept, so the connect's error
// names it, not Network.framework's general "bad certificate".
#if defined(__APPLE__)
#include "korvid/net_tls/module.h"
#include "korvid/net/tls_backend.h"
#include "korvid/core/atomic.h"
#include "korvid/core/base64.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/sha256.h"
#include <new>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <Network/Network.h>
#include <Security/Security.h>
#include <dispatch/dispatch.h>

namespace kv {

namespace {

// Every callback's queue: serial, so a session's handlers never run at once.
dispatch_queue_t queue() {
    static dispatch_queue_t q = dispatch_queue_create("org.korvid.net_tls", DISPATCH_QUEUE_SERIAL);
    return q;
}

constexpr u32 kRx = 64 * 1024;     // plaintext received and not yet given to the holder, at most
constexpr u32 kTxMost = 64 * 1024; // plaintext handed to the connection and not yet sent, at most

// ---- Words and numbers -----------------------------------------------------------------------

// A CF string as UTF-8, for a log line.
void cf_words(CFStringRef s, char* out, u32 cap) {
    out[0] = 0;
    if (!s || !CFStringGetCString(s, out, (CFIndex)cap, kCFStringEncodingUTF8)) format(out, cap, "no detail");
}

void cf_error_words(CFErrorRef e, char* out, u32 cap) {
    if (!e) { format(out, cap, "no detail"); return; }
    CFStringRef d = CFErrorCopyDescription(e);
    cf_words(d, out, cap);
    if (d) CFRelease(d);
}

// A NetAddr from Network.framework's endpoint; none for a name or a missing one.
NetAddr from_endpoint(nw_endpoint_t ep) {
    NetAddr a;
    if (!ep || nw_endpoint_get_type(ep) != nw_endpoint_type_address) return a;
    const sockaddr* sa = nw_endpoint_get_address(ep);
    if (!sa) return a;
    if (sa->sa_family == AF_INET) {
        const sockaddr_in* in = (const sockaddr_in*)sa;
        a.family = NetFamily::V4;
        a.port = ntohs(in->sin_port);
        memcpy(a.ip, &in->sin_addr, 4);
    } else if (sa->sa_family == AF_INET6) {
        const sockaddr_in6* in = (const sockaddr_in6*)sa;
        static const u8 mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (!memcmp(&in->sin6_addr, mapped, 12)) { // the IPv4 address it carries, as everywhere else in the engine
            a.family = NetFamily::V4;
            memcpy(a.ip, (const u8*)&in->sin6_addr + 12, 4);
        } else {
            a.family = NetFamily::V6;
            memcpy(a.ip, &in->sin6_addr, 16);
            a.scope = in->sin6_scope_id;
        }
        a.port = ntohs(in->sin6_port);
    }
    return a;
}

nw_endpoint_t to_endpoint(const NetAddr& a) {
    sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    if (a.family == NetFamily::V4) {
        sockaddr_in* in = (sockaddr_in*)&ss;
        in->sin_len = sizeof *in;
        in->sin_family = AF_INET;
        in->sin_port = htons(a.port);
        memcpy(&in->sin_addr, a.ip, 4);
    } else {
        sockaddr_in6* in = (sockaddr_in6*)&ss;
        in->sin6_len = sizeof *in;
        in->sin6_family = AF_INET6;
        in->sin6_port = htons(a.port);
        memcpy(&in->sin6_addr, a.ip, 16);
        in->sin6_scope_id = a.scope;
    }
    return nw_endpoint_create_address((const sockaddr*)&ss);
}

// Network.framework's error, as Err's: the OS's errno for a connection that could not be
// made or broke, the Tls names for TLS's own (OSStatus, errSSL*). A peer's alert about this
// end's certificate is TlsIdentity; anything else TLS says, TlsProtocol.
i32 error_of(nw_error_t e) {
    if (!e) return 0;
    int code = nw_error_get_error_code(e);
    switch (nw_error_get_error_domain(e)) {
    case nw_error_domain_posix: return code == ECANCELED ? (i32)Err::Cancelled : code ? code : (i32)Err::Io;
    case nw_error_domain_dns: return Err::NoName;
    case nw_error_domain_tls:
        switch (code) {
        case errSSLClosedNoNotify: return Err::TlsTruncated;
        case errSSLClosedAbort: case errSSLTransportReset: return Err::Reset;
        case errSSLCertExpired: case errSSLCertNotYetValid: return Err::TlsExpired;
        case errSSLHostNameMismatch: return Err::TlsName;
        case errSSLBadCert: case errSSLXCertChainInvalid: case errSSLUnknownRootCert: case errSSLNoRootCert: return Err::TlsUntrusted;
        case errSSLPeerBadCert: case errSSLPeerUnsupportedCert: case errSSLPeerCertRevoked: case errSSLPeerCertExpired:
        case errSSLPeerCertUnknown: case errSSLPeerUnknownCA: case errSSLPeerAccessDenied: case errSSLCertificateRequired:
            return Err::TlsIdentity;
        default: return Err::TlsProtocol;
        }
    default: return Err::Io;
    }
}

// What a TLS 1.2 or 1.3 suite is called (IANA's names, as OpenSSL's are for 1.3).
void suite_name(u16 s, char* out, u32 cap) {
    const char* n = nullptr;
    switch (s) {
    case 0x1301: n = "TLS_AES_128_GCM_SHA256"; break;
    case 0x1302: n = "TLS_AES_256_GCM_SHA384"; break;
    case 0x1303: n = "TLS_CHACHA20_POLY1305_SHA256"; break;
    case 0xC02B: n = "TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256"; break;
    case 0xC02C: n = "TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384"; break;
    case 0xC02F: n = "TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256"; break;
    case 0xC030: n = "TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384"; break;
    case 0xCCA8: n = "TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256"; break;
    case 0xCCA9: n = "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256"; break;
    default: break;
    }
    if (n) format(out, cap, "%s", n);
    else format(out, cap, "TLS_0x%04X", (unsigned)s);
}

// ---- DER: a certificate's SubjectPublicKeyInfo, for pins -----------------------------------

// One element at `p`: its tag, where its contents start and how long they are. False at the end
// or for a length this does not read.
bool der_next(const u8* p, const u8* end, u8* tag, const u8** body, usize* len, const u8** after) {
    if (end - p < 2) return false;
    *tag = p[0];
    usize n = p[1];
    const u8* q = p + 2;
    if (n & 0x80) {
        u32 bytes = (u32)(n & 0x7f);
        if (!bytes || bytes > 4 || (usize)(end - q) < bytes) return false;
        n = 0;
        for (u32 i = 0; i < bytes; ++i) n = (n << 8) | *q++;
    }
    if ((usize)(end - q) < n) return false;
    *body = q;
    *len = n;
    *after = q + n;
    return true;
}

// The SubjectPublicKeyInfo of a certificate's DER, whole (its tag and length too).
bool der_spki(const u8* cert, usize size, const u8** spki, usize* spki_len) {
    u8 tag;
    const u8 *body, *after, *end = cert + size;
    usize len;
    if (!der_next(cert, end, &tag, &body, &len, &after) || tag != 0x30) return false; // Certificate
    if (!der_next(body, body + len, &tag, &body, &len, &after) || tag != 0x30) return false; // tbsCertificate
    const u8* p = body;
    const u8* tbs_end = body + len;
    // [0] version (optional), serial, signature, issuer, validity, subject, then the key.
    u32 index = 0;
    for (;;) {
        const u8* start = p;
        if (!der_next(p, tbs_end, &tag, &body, &len, &after)) return false;
        if (index == 0 && tag == 0xA0) { p = after; continue; }
        if (index == 5) {
            if (tag != 0x30) return false;
            *spki = start;
            *spki_len = (usize)(after - start);
            return true;
        }
        ++index;
        p = after;
    }
}

// The leaf's extensions: its subjectAltName and extKeyUsage values (each a SEQUENCE's
// contents), either absent. False if the certificate does not parse that far.
bool der_extensions(const u8* cert, usize size, Span<const u8>* san, Span<const u8>* eku) {
    *san = *eku = Span<const u8>();
    u8 tag;
    const u8 *body, *after, *end = cert + size;
    usize len;
    if (!der_next(cert, end, &tag, &body, &len, &after) || tag != 0x30) return false;
    if (!der_next(body, body + len, &tag, &body, &len, &after) || tag != 0x30) return false;
    const u8* tbs_end = body + len;
    for (const u8* p = body; p < tbs_end; p = after) {
        if (!der_next(p, tbs_end, &tag, &body, &len, &after)) return false;
        if (tag != 0xA3) continue; // [3] extensions
        const u8* exts_end;
        if (!der_next(body, body + len, &tag, &body, &len, &exts_end) || tag != 0x30) return false;
        const u8* list_end = body + len;
        for (const u8* q = body; q < list_end;) {
            const u8 *ext, *ext_after;
            usize ext_len;
            if (!der_next(q, list_end, &tag, &ext, &ext_len, &ext_after) || tag != 0x30) return false;
            q = ext_after;
            const u8 *oid, *f_after;
            usize oid_len;
            if (!der_next(ext, ext + ext_len, &tag, &oid, &oid_len, &f_after) || tag != 0x06) return false;
            const u8* f = f_after;
            const u8 *val, *v_after;
            usize val_len;
            if (!der_next(f, ext + ext_len, &tag, &val, &val_len, &v_after)) return false;
            if (tag == 0x01 && !der_next(v_after, ext + ext_len, &tag, &val, &val_len, &v_after)) return false; // critical
            if (tag != 0x04) return false;
            const u8 *seq, *s_after;
            usize seq_len;
            if (!der_next(val, val + val_len, &tag, &seq, &seq_len, &s_after) || tag != 0x30) continue;
            if (oid_len == 3 && oid[0] == 0x55 && oid[1] == 0x1D && oid[2] == 0x11) *san = Span<const u8>(seq, (u32)seq_len);
            if (oid_len == 3 && oid[0] == 0x55 && oid[1] == 0x1D && oid[2] == 0x25) *eku = Span<const u8>(seq, (u32)seq_len);
        }
        return true;
    }
    return true;
}

// A host name against a certificate's DNS name: case aside, and a wildcard for the whole
// leftmost label only.
bool dns_matches(const char* host, const u8* pat, usize n) {
    usize h = strlen(host);
    if (h && host[h - 1] == '.') --h;
    auto lower = [](u8 ch) { return (u8)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); };
    if (n > 2 && pat[0] == '*' && pat[1] == '.') {
        const char* dot = (const char*)memchr(host, '.', h);
        if (!dot || dot == host) return false;
        usize rest = h - (usize)(dot - host);
        if (rest != n - 1) return false;
        for (usize i = 0; i < rest; ++i) if (lower((u8)dot[i]) != lower(pat[1 + i])) return false;
        return true;
    }
    if (h != n) return false;
    for (usize i = 0; i < n; ++i) if (lower((u8)host[i]) != lower(pat[i])) return false;
    return true;
}

// The leaf's subjectAltName holds `name` (a host name, or an address's text) and its
// extKeyUsage, when it has one, allows a server's (or a client's) use. 0, TlsName or
// TlsUntrusted. What the SSL policy checks, done here for a chain that policy refuses only
// for its validity's length (check_peer).
i32 check_leaf(SecTrustRef t, const char* name, bool client_cert) {
    CFArrayRef chain = SecTrustCopyCertificateChain(t);
    if (!chain || !CFArrayGetCount(chain)) { if (chain) CFRelease(chain); return Err::TlsUntrusted; }
    CFDataRef der = SecCertificateCopyData((SecCertificateRef)CFArrayGetValueAtIndex(chain, 0));
    CFRelease(chain);
    if (!der) return Err::TlsUntrusted;
    Span<const u8> san, eku;
    i32 err = der_extensions(CFDataGetBytePtr(der), (usize)CFDataGetLength(der), &san, &eku) ? 0 : (i32)Err::TlsUntrusted;
    if (!err && eku.len) {
        static const u8 kServer[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01}, kClient[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x02};
        static const u8 kAny[] = {0x55, 0x1D, 0x25, 0x00};
        const u8* want = client_cert ? kClient : kServer;
        bool ok = false;
        u8 tag;
        const u8 *v, *after;
        usize n;
        for (const u8* p = eku.data; p < eku.data + eku.len && der_next(p, eku.data + eku.len, &tag, &v, &n, &after); p = after)
            if (tag == 0x06 && ((n == 8 && !memcmp(v, want, 8)) || (n == 4 && !memcmp(v, kAny, 4)))) ok = true;
        if (!ok) err = Err::TlsUntrusted;
    }
    if (!err && name) {
        NetAddr ip;
        bool is_ip = net_addr_parse(name, &ip);
        bool ok = false;
        u8 tag;
        const u8 *v, *after;
        usize n;
        for (const u8* p = san.data; p && p < san.data + san.len && der_next(p, san.data + san.len, &tag, &v, &n, &after); p = after) {
            if (!is_ip && tag == 0x82 && dns_matches(name, v, n)) ok = true;
            if (is_ip && tag == 0x87 && n == (ip.family == NetFamily::V4 ? 4u : 16u) && !memcmp(v, ip.ip, n)) ok = true;
        }
        if (!ok) err = Err::TlsName;
    }
    CFRelease(der);
    return err;
}

// ---- Roots and identities ------------------------------------------------------------------

// Each PEM certificate in `pem`, as SecCertificateRef. Null with *err when there is none.
CFArrayRef roots_of(Span<const u8> pem, i32* err) {
    CFMutableArrayRef out = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    if (!out) { *err = Err::NoMemory; return nullptr; }
    bool short_of_memory = false;
    const char* t = (const char*)pem.data;
    const char* end = t + pem.len;
    static const char kBegin[] = "-----BEGIN CERTIFICATE-----";
    static const char kEnd[] = "-----END CERTIFICATE-----";
    bool bad = false;
    for (const char* p = t; p < end;) {
        const char* b = nullptr;
        for (const char* q = p; q + sizeof kBegin - 1 <= end; ++q)
            if (!memcmp(q, kBegin, sizeof kBegin - 1)) { b = q; break; }
        if (!b) break;
        const char* body = b + sizeof kBegin - 1;
        const char* e = nullptr;
        for (const char* q = body; q + sizeof kEnd - 1 <= end; ++q)
            if (!memcmp(q, kEnd, sizeof kEnd - 1)) { e = q; break; }
        if (!e) { bad = true; break; }
        // The base64 without its line breaks.
        usize n = (usize)(e - body);
        char* text = (char*)mem_alloc(n + 1);
        if (!text) { short_of_memory = true; break; }
        usize k = 0;
        for (const char* q = body; q < e; ++q) if (*q != '\r' && *q != '\n' && *q != ' ' && *q != '\t') text[k++] = *q;
        u8* der = (u8*)mem_alloc(base64_decoded_max(k) + 1);
        if (!der) { mem_free(text); short_of_memory = true; break; }
        usize der_len = 0;
        bool ok = base64_decode(text, k, der, &der_len);
        mem_free(text);
        SecCertificateRef c = nullptr;
        if (ok) {
            CFDataRef d = CFDataCreate(nullptr, der, (CFIndex)der_len);
            c = d ? SecCertificateCreateWithData(nullptr, d) : nullptr;
            if (d) CFRelease(d);
            else short_of_memory = true;
        }
        mem_free(der);
        if (!c) { bad = true; break; }
        CFArrayAppendValue(out, c);
        CFRelease(c);
        p = e + sizeof kEnd - 1;
    }
    if (short_of_memory) {
        KV_WARN("net_tls", "NetTls roots: no memory to read them");
        CFRelease(out);
        *err = Err::NoMemory;
        return nullptr;
    }
    if (bad || !CFArrayGetCount(out)) {
        KV_WARN("net_tls", "NetTls roots: %s in %u bytes", bad ? "a PEM certificate that does not parse" : "no PEM certificate", pem.len);
        CFRelease(out);
        *err = Err::Malformed;
        return nullptr;
    }
    return out;
}

// A PKCS#12 blob's identity and the certificates after its own, kept in this process alone
// (kSecImportToMemoryOnly: nothing is written to a keychain). False with *err.
bool identity_of(const NetIdentity& id, SecIdentityRef* out, CFArrayRef* chain, i32* err) {
    *out = nullptr;
    *chain = nullptr;
    if (id.stored) {
        // A keychain item's label: an identity the user's keychain already holds. The label is
        // matched here, not in the query: macOS's keychain gives any identity for a query by
        // kSecAttrLabel, whatever its label.
        CFStringRef label = CFStringCreateWithCString(nullptr, id.stored, kCFStringEncodingUTF8);
        const void* keys[] = {kSecClass, kSecReturnRef, kSecReturnAttributes, kSecMatchLimit};
        const void* values[] = {kSecClassIdentity, kCFBooleanTrue, kCFBooleanTrue, kSecMatchLimitAll};
        CFDictionaryRef q = CFDictionaryCreate(nullptr, keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFTypeRef found = nullptr;
        OSStatus st = SecItemCopyMatching(q, &found);
        CFRelease(q);
        SecIdentityRef match = nullptr;
        if (st == errSecSuccess && found && CFGetTypeID(found) == CFArrayGetTypeID()) {
            for (CFIndex i = 0, n = CFArrayGetCount((CFArrayRef)found); i < n && !match; ++i) {
                CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex((CFArrayRef)found, i);
                CFTypeRef l = CFDictionaryGetValue(d, kSecAttrLabel);
                if (l && CFEqual(l, label)) {
                    match = (SecIdentityRef)CFDictionaryGetValue(d, kSecValueRef);
                    if (match) CFRetain(match);
                }
            }
        }
        if (found) CFRelease(found);
        CFRelease(label);
        if (!match) {
            // A program with no keychain entitlement (a test spawned in the Simulator) can reach
            // no identity at all: for it, none of that label is there either.
            if (st == errSecMissingEntitlement)
                KV_WARN("net_tls", "NetIdentity::stored \"%s\": this program may not read the keychain (no keychain entitlement)", id.stored);
            else
                KV_WARN("net_tls", "NetIdentity::stored \"%s\": no identity of that label in the keychain (%d)", id.stored, (int)st);
            *err = st == errSecSuccess || st == errSecItemNotFound || st == errSecMissingEntitlement ? (i32)Err::NotFound : (i32)Err::Invalid;
            return false;
        }
        *out = match;
        return true;
    }
    CFDataRef data = CFDataCreate(nullptr, id.pkcs12.data, (CFIndex)id.pkcs12.len);
    CFStringRef pass = CFStringCreateWithCString(nullptr, id.password ? id.password : "", kCFStringEncodingUTF8);
    const void* keys[] = {kSecImportExportPassphrase, kSecImportToMemoryOnly};
    const void* values[] = {pass, kCFBooleanTrue};
    CFDictionaryRef opts = CFDictionaryCreate(nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef items = nullptr;
    OSStatus st = SecPKCS12Import(data, opts, &items);
    CFRelease(opts);
    CFRelease(pass);
    CFRelease(data);
    if (st != errSecSuccess || !items || !CFArrayGetCount(items)) {
        CFStringRef why = SecCopyErrorMessageString(st, nullptr);
        char words[160];
        cf_words(why, words, sizeof words);
        if (why) CFRelease(why);
        KV_WARN("net_tls", "NetIdentity: not a PKCS#12 blob this password opens (%s)", words);
        if (items) CFRelease(items);
        *err = Err::Malformed;
        return false;
    }
    CFDictionaryRef first = (CFDictionaryRef)CFArrayGetValueAtIndex(items, 0);
    SecIdentityRef ident = (SecIdentityRef)CFDictionaryGetValue(first, kSecImportItemIdentity);
    CFArrayRef certs = (CFArrayRef)CFDictionaryGetValue(first, kSecImportItemCertChain);
    if (!ident) {
        KV_WARN("net_tls", "NetIdentity: the PKCS#12 blob holds no key with its certificate");
        CFRelease(items);
        *err = Err::Malformed;
        return false;
    }
    CFRetain(ident);
    *out = ident;
    // The chain after the leaf: what is sent with it.
    if (certs && CFArrayGetCount(certs) > 1) {
        CFMutableArrayRef rest = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
        for (CFIndex i = 1; i < CFArrayGetCount(certs); ++i) CFArrayAppendValue(rest, CFArrayGetValueAtIndex(certs, i));
        *chain = rest;
    }
    CFRelease(items);
    return true;
}

// ---- Contexts ----------------------------------------------------------------------------

struct Ctx {
    u32            refs;           // atomic: net's, and each session and listener made from it
    bool           server, check_nothing, require_peer, tls12;
    NetTrust       trust;
    CFArrayRef     roots;          // the caller's, as SecCertificateRef; null without
    SecIdentityRef identity;       // this end's; null without
    CFArrayRef     chain;          // the certificates sent after its own; null without
    sec_identity_t sec_id;         // the two together, as Network.framework takes them
    Span<const u8> pins;           // NetTls's bytes: alive as long as the context (net's rule)
    const char*    alpn;           // likewise
    u32            alpn_count;
};

void ctx_retain(Ctx* c) { atomic_add_fetch(&c->refs, 1u, MO_RELAXED); }

void ctx_release(Ctx* c) {
    if (atomic_sub_fetch(&c->refs, 1u, MO_ACQ_REL)) return;
    if (c->sec_id) sec_release(c->sec_id);
    if (c->chain) CFRelease(c->chain);
    if (c->identity) CFRelease(c->identity);
    if (c->roots) CFRelease(c->roots);
    c->~Ctx();
    mem_free(c);
}

// ALPN's names, comma separated: each 1 to 255 bytes, the list on the wire 255 at most (as
// OpenSSL's check). The count, or -1.
i32 alpn_names(const char* list) {
    u32 wire = 0, count = 0;
    for (const char* p = list; *p;) {
        const char* e = p;
        while (*e && *e != ',') ++e;
        usize n = (usize)(e - p);
        if (!n || n > 255) return -1;
        wire += 1 + (u32)n;
        ++count;
        p = *e ? e + 1 : e;
    }
    return wire > 255 ? -1 : (i32)count;
}

void* ctx_make(const NetTls& tls, bool server, i32* err) {
    bool check_nothing = false;
#if KV_DEV
    check_nothing = tls.trust == NetTrust::None;
#endif
    const char* invalid = nullptr;
    if (tls.pins.len % 32) invalid = "NetTls::pins is SHA-256 hashes, 32 bytes each";
    else if (tls.pins.len && check_nothing) invalid = "pins narrow a verified chain, and NetTrust::None verifies nothing";
    else if (server && tls.require_peer && !tls.roots.len) invalid = "require_peer needs the roots a client's certificate must chain to";
    else if (!server && tls.require_peer) invalid = "require_peer is a listener's";
    else if (tls.alpn && alpn_names(tls.alpn) < 0) invalid = "NetTls::alpn: a name past 255 bytes, or the list past 255";
    else if (server && !tls.identity.pkcs12.len && !tls.identity.stored) invalid = "a TLS listener needs an identity (NetTls::identity): its certificate and key";
    else if (!server && !check_nothing && tls.trust == NetTrust::Only && !tls.roots.len) invalid = "NetTrust::Only with no roots trusts nothing";
    if (invalid) {
        KV_WARN("net_tls", "NetTls: %s", invalid);
        *err = Err::Invalid;
        return nullptr;
    }
    Ctx* c = mem_new<Ctx>();
    if (!c) { *err = Err::NoMemory; return nullptr; }
    c->refs = 1;
    c->server = server;
    c->check_nothing = check_nothing;
    c->require_peer = server && tls.require_peer;
    c->trust = tls.trust;
    c->pins = tls.pins;
    c->alpn = tls.alpn;
    c->alpn_count = tls.alpn ? (u32)alpn_names(tls.alpn) : 0;
    const char* v = getenv("KV_NET_TLS13");
    c->tls12 = v && v[0] == '0'; // TLS 1.2 alone, to test that path (Decided 8)
    bool want_roots = c->require_peer || (!server && !check_nothing && tls.trust != NetTrust::System && tls.roots.len);
    if (want_roots && !(c->roots = roots_of(tls.roots, err))) { ctx_release(c); return nullptr; }
    if (server || tls.identity.pkcs12.len || tls.identity.stored) {
        if (!identity_of(tls.identity, &c->identity, &c->chain, err)) { ctx_release(c); return nullptr; }
        c->sec_id = c->chain ? sec_identity_create_with_certificates(c->identity, c->chain) : sec_identity_create(c->identity);
        if (!c->sec_id) {
            KV_WARN("net_tls", "NetIdentity: Network.framework would not take it");
            *err = Err::Malformed;
            ctx_release(c);
            return nullptr;
        }
    }
    return c;
}

void ctx_free(void* p) { ctx_release((Ctx*)p); }

// The peer's chain, checked: SecTrust with the SSL policy for `name` (a host name or an
// address's text; null for a client's certificate, the client policy then) and the anchors
// the context says, then the pins. 0, or the Tls name of what failed, with a log line.
i32 check_peer(const Ctx& c, SecTrustRef t, const char* name, bool client_cert, const char* who) {
    CFStringRef host = name ? CFStringCreateWithCString(nullptr, name, kCFStringEncodingUTF8) : nullptr;
    SecPolicyRef policy = SecPolicyCreateSSL(!client_cert, client_cert ? nullptr : host);
    SecTrustSetPolicies(t, policy);
    SecTrustSetNetworkFetchAllowed(t, false); // the chain from what the peer sent and the anchors, as OpenSSL's
    if (client_cert || c.trust == NetTrust::Only) {
        SecTrustSetAnchorCertificates(t, c.roots);
        SecTrustSetAnchorCertificatesOnly(t, true);
    } else if (c.trust == NetTrust::SystemAnd && c.roots) {
        SecTrustSetAnchorCertificates(t, c.roots);
        SecTrustSetAnchorCertificatesOnly(t, false); // the system's as well
    }
    CFErrorRef e = nullptr;
    bool ok = SecTrustEvaluateWithError(t, &e);
    i32 err = 0;
    // Apple's TLS policy refuses a server's certificate valid for longer than 825 days, a rule
    // for the public authorities that OpenSSL and SChannel do not have. A chain under the
    // caller's own roots is held to the others' rules instead: its chain and dates by the
    // basic X.509 policy, its name and its key's use checked here.
    bool own_roots = c.roots && (client_cert || c.trust != NetTrust::System);
    if (!ok && own_roots && e && CFErrorGetCode(e) == errSecCertificateValidityPeriodTooLong) {
        CFRelease(e);
        e = nullptr;
        SecPolicyRef basic = SecPolicyCreateBasicX509();
        SecTrustSetPolicies(t, basic);
        CFRelease(basic);
        ok = SecTrustEvaluateWithError(t, &e);
        if (ok && (err = check_leaf(t, client_cert ? nullptr : name, client_cert)))
            KV_INFO("net_tls", "TLS %s %s: %s (its subjectAltName or extKeyUsage)", client_cert ? "from" : "to", who, os_error_text(err));
    }
    if (!ok) {
        CFIndex code = e ? CFErrorGetCode(e) : 0;
        err = code == errSecCertificateExpired || code == errSecCertificateNotValidYet ? (i32)Err::TlsExpired
            : code == errSecHostNameMismatch                                           ? (i32)Err::TlsName
                                                                                       : (i32)Err::TlsUntrusted;
        char words[300];
        cf_error_words(e, words, sizeof words);
        KV_INFO("net_tls", "TLS %s %s: %s (%s; %d)", client_cert ? "from" : "to", who, os_error_text(err), words, (int)code);
    }
    if (e) CFRelease(e);
    if (!err && c.pins.len) {
        bool found = false;
        CFArrayRef chain = SecTrustCopyCertificateChain(t);
        CFIndex n = chain ? CFArrayGetCount(chain) : 0;
        for (CFIndex i = 0; i < n && !found; ++i) {
            CFDataRef der = SecCertificateCopyData((SecCertificateRef)CFArrayGetValueAtIndex(chain, i));
            const u8* spki;
            usize spki_len;
            if (der && der_spki(CFDataGetBytePtr(der), (usize)CFDataGetLength(der), &spki, &spki_len)) {
                u8 hash[32];
                sha256(spki, spki_len, hash);
                for (u32 k = 0; k + 32 <= c.pins.len && !found; k += 32) found = !memcmp(hash, c.pins.data + k, 32);
            }
            if (der) CFRelease(der);
        }
        if (chain) CFRelease(chain);
        if (!found) {
            KV_INFO("net_tls", "TLS to %s: no key in its %d certificates is one of the %u pinned", who, (int)n, c.pins.len / 32);
            err = Err::TlsPin;
        }
    }
    CFRelease(policy);
    if (host) CFRelease(host);
    return err;
}

// ---- Sessions ----------------------------------------------------------------------------

struct Session {
    u32              refs;        // atomic
    OsMutex          lock;        // everything below
    Ctx*             ctx;
    nw_connection_t  conn;
    NetTlsWake       wake;
    bool             alive;       // net has not ended it: wakes go to it
    bool             server, started, ready, cancelled;
    i32              err;         // what ended it, by name
    i32              verify_err;  // what the check found, which the connection's own error stands for
    char             check[256];  // the name the certificate is checked against: a host name, or an address's text
    char             who[300];    // for log lines
    u8*              rx;          // plaintext received, kRx
    u32              rx_len;
    bool             rx_pending, rx_end;
    u32              tx_inflight;
    bool             shut_queued, shut_done;
    bool             cancel_when_sent; // ended with sends under way: cancelled once they are done
    bool             end_said, shut_said;
    NetConnInfo      got;         // TLS's fields and the addresses, at ready
};

void session_retain(Session* s) { atomic_add_fetch(&s->refs, 1u, MO_RELAXED); }

void session_release(Session* s) {
    if (atomic_sub_fetch(&s->refs, 1u, MO_ACQ_REL)) return;
    if (s->conn) nw_release(s->conn);
    mem_free(s->rx);
    ctx_release(s->ctx);
    os_mutex_destroy(&s->lock);
    s->~Session();
    mem_free(s);
}

// Under the lock: net told, if it still holds the session.
void poke(Session& s) {
    if (s.alive && s.wake.fn) s.wake.fn(s.wake.user);
}

// The connection is ready: what TLS agreed, the peer's certificate and both addresses.
void take_info(Session& s) {
    nw_protocol_definition_t def = nw_protocol_copy_tls_definition();
    nw_protocol_metadata_t md = nw_connection_copy_protocol_metadata(s.conn, def);
    nw_release(def);
    if (md) {
        sec_protocol_metadata_t sm = nw_tls_copy_sec_protocol_metadata(md);
        if (sm) {
            s.got.tls_version = (u16)sec_protocol_metadata_get_negotiated_tls_protocol_version(sm);
            suite_name((u16)sec_protocol_metadata_get_negotiated_tls_ciphersuite(sm), s.got.cipher, sizeof s.got.cipher);
            if (const char* p = sec_protocol_metadata_copy_negotiated_protocol(sm)) {
                format(s.got.alpn, sizeof s.got.alpn, "%s", p);
                free((void*)p);
            }
            __block bool first = true;
            u8* fp = s.got.peer_sha256;
            sec_protocol_metadata_access_peer_certificate_chain(sm, ^(sec_certificate_t cert) {
                if (!first) return;
                first = false;
                SecCertificateRef ref = sec_certificate_copy_ref(cert);
                if (!ref) return;
                if (CFDataRef der = SecCertificateCopyData(ref)) {
                    sha256(CFDataGetBytePtr(der), (usize)CFDataGetLength(der), fp);
                    CFRelease(der);
                }
                CFRelease(ref);
            });
            sec_release(sm);
        }
        nw_release(md);
    }
    if (nw_path_t path = nw_connection_copy_current_path(s.conn)) {
        nw_endpoint_t r = nw_path_copy_effective_remote_endpoint(path);
        nw_endpoint_t l = nw_path_copy_effective_local_endpoint(path);
        if (r) { NetAddr a = from_endpoint(r); if (a.family != NetFamily::None) s.got.peer = a; nw_release(r); }
        if (l) { s.got.local = from_endpoint(l); nw_release(l); }
        nw_release(path);
    }
}

void on_state(Session* s, nw_connection_state_t st, nw_error_t e) {
    os_mutex_lock(&s->lock);
    switch (st) {
    case nw_connection_state_waiting:
        // Network.framework would wait for a better path and try again; net's connect has a
        // deadline and the next address instead, so a wait with a reason is a failure. What
        // the check found stands for TLS's general refusal.
        if (e && !s->err) s->err = s->verify_err ? s->verify_err : error_of(e);
        break;
    case nw_connection_state_ready:
        s->ready = true;
        take_info(*s);
        break;
    case nw_connection_state_failed:
        if (!s->err) s->err = s->verify_err ? s->verify_err : e ? error_of(e) : (i32)Err::Io;
        break;
    case nw_connection_state_cancelled:
        s->cancelled = true;
        if (!s->err) s->err = Err::Reset;
        break;
    default: break;
    }
    poke(*s);
    os_mutex_unlock(&s->lock);
    if (st == nw_connection_state_cancelled) session_release(s); // the state handler's: nothing comes after it
}

// Under the lock: a receive into what room `rx` has, unless one is under way.
void receive(Session& s) {
    if (s.rx_pending || s.rx_end || s.err || !s.ready || s.cancelled || s.rx_len == kRx) return;
    s.rx_pending = true;
    session_retain(&s);
    Session* sp = &s;
    nw_connection_receive(s.conn, 1, kRx - s.rx_len, ^(dispatch_data_t content, nw_content_context_t context, bool is_complete, nw_error_t error) {
        os_mutex_lock(&sp->lock);
        sp->rx_pending = false;
        if (content) {
            dispatch_data_apply(content, ^bool(dispatch_data_t, size_t, const void* buffer, size_t size) {
                u32 n = (u32)(size < kRx - sp->rx_len ? size : kRx - sp->rx_len);
                memcpy(sp->rx + sp->rx_len, buffer, n);
                sp->rx_len += n;
                return true;
            });
        }
        if (error) {
            if (!sp->err) sp->err = error_of(error);
        } else if (is_complete && (!context || nw_content_context_get_is_final(context))) {
            // The peer's close. TLS's comes in a context of TLS's own, with its metadata; the
            // stream's end with no close_notify before it comes in the default final context.
            nw_protocol_definition_t tls = nw_protocol_copy_tls_definition();
            nw_protocol_metadata_t md = context ? nw_content_context_copy_protocol_metadata(context, tls) : nullptr;
            if (md) sp->rx_end = true;
            else if (!sp->err) sp->err = Err::TlsTruncated;
            if (md) nw_release(md);
            nw_release(tls);
        }
        poke(*sp);
        os_mutex_unlock(&sp->lock);
        session_release(sp);
    });
}

// Null when refused.
Session* session_new(Ctx* c, bool server) {
    Session* s = mem_new<Session>();
    if (!s) return nullptr;
    s->refs = 1; // net's
    os_mutex_init(&s->lock);
    s->ctx = c;
    ctx_retain(c);
    s->server = server;
    s->alive = true;
    s->rx = (u8*)mem_alloc(kRx);
    if (!s->rx) { session_release(s); return nullptr; }
    return s;
}

// TLS's options as the context says, for a connection (a client's: `s`, with the name it
// checks and sends) or a listener's (s null).
void configure(sec_protocol_options_t o, Ctx* c, Session* s, const char* sni) {
    sec_protocol_options_set_min_tls_protocol_version(o, tls_protocol_version_TLSv12); // 1.2 the floor
    if (c->tls12) sec_protocol_options_set_max_tls_protocol_version(o, tls_protocol_version_TLSv12);
    if (c->alpn) {
        char name[256];
        for (const char* p = c->alpn; *p;) {
            const char* e = p;
            while (*e && *e != ',') ++e;
            format(name, sizeof name, "%.*s", (int)(e - p), p);
            sec_protocol_options_add_tls_application_protocol(o, name);
            p = *e ? e + 1 : e;
        }
    }
    if (c->sec_id) sec_protocol_options_set_local_identity(o, c->sec_id);
    if (s) {
        if (sni) sec_protocol_options_set_tls_server_name(o, sni);
        // The client's check, ours (the verify block stands in for Network.framework's own).
        sec_protocol_options_set_verify_block(o, ^(sec_protocol_metadata_t, sec_trust_t trust, sec_protocol_verify_complete_t complete) {
            if (s->ctx->check_nothing) {
                KV_WARN("net_tls", "TLS to %s: NetTrust::None, nothing is checked (dev and debug only)", s->who);
                complete(true);
                return;
            }
            SecTrustRef t = sec_trust_copy_ref(trust);
            i32 err = t ? check_peer(*s->ctx, t, s->check, false, s->who) : (i32)Err::TlsUntrusted;
            if (t) CFRelease(t);
            os_mutex_lock(&s->lock);
            s->verify_err = err;
            os_mutex_unlock(&s->lock);
            complete(err == 0);
        }, queue());
    } else if (c->require_peer) {
        // A listener that requires a client's certificate under its roots. Who it is is its
        // fingerprint, the owner's to judge: its name is not checked.
        sec_protocol_options_set_peer_authentication_required(o, true);
        sec_protocol_options_set_verify_block(o, ^(sec_protocol_metadata_t, sec_trust_t trust, sec_protocol_verify_complete_t complete) {
            SecTrustRef t = sec_trust_copy_ref(trust);
            i32 err = t ? check_peer(*c, t, nullptr, true, "a client") : (i32)Err::TlsUntrusted;
            if (t) CFRelease(t);
            complete(err == 0);
        }, queue());
    }
}

nw_parameters_t parameters(Ctx* c, Session* s, const char* sni, bool nodelay) {
    nw_parameters_configure_protocol_block_t tls = ^(nw_protocol_options_t opts) {
        sec_protocol_options_t so = nw_tls_copy_sec_protocol_options(opts);
        configure(so, c, s, sni);
        sec_release(so);
    };
    nw_parameters_configure_protocol_block_t tcp = ^(nw_protocol_options_t opts) {
        nw_tcp_options_set_no_delay(opts, nodelay);
    };
    nw_parameters_t p = nw_parameters_create_secure_tcp(tls, tcp);
    nw_parameters_set_prefer_no_proxy(p, true); // to the address net chose, as a socket of its own would go
    return p;
}

void* open(void* ctx, const char* name, const NetAddr& to, bool nodelay, NetTlsWake wake, i32* err) {
    Ctx* c = (Ctx*)ctx;
    Session* s = session_new(c, false);
    if (!s) { *err = Err::NoMemory; return nullptr; }
    s->wake = wake;
    // The name is always checked: a host name against the certificate's names, sent as SNI;
    // an address against its IP entries, and no SNI (RFC 6066 has none for an address).
    NetAddr literal;
    const char* sni = nullptr;
    if (name && !net_addr_parse(name, &literal)) {
        format(s->check, sizeof s->check, "%s", name);
        sni = s->check;
    } else net_addr_format(name ? literal : to, s->check, sizeof s->check, false);
    char addr[kNetAddrText];
    net_addr_format(to, addr, sizeof addr);
    format(s->who, sizeof s->who, "%s", name ? name : addr);
    nw_endpoint_t ep = to_endpoint(to);
    nw_parameters_t p = parameters(c, s, sni, nodelay);
    s->conn = nw_connection_create(ep, p);
    nw_release(p);
    nw_release(ep);
    if (!s->conn) {
        session_release(s);
        *err = Err::NoMemory;
        return nullptr;
    }
    return s;
}

// The first step: the handlers set and the connection started. Under the lock.
void start(Session& s) {
    s.started = true;
    session_retain(&s); // the state handler's, until cancelled
    Session* sp = &s;
    nw_connection_set_queue(s.conn, queue());
    nw_connection_set_state_changed_handler(s.conn, ^(nw_connection_state_t st, nw_error_t e) { on_state(sp, st, e); });
    nw_connection_start(s.conn);
}

i32 step(void* p, NetTlsIo& io, u32* flags) {
    Session& s = *(Session*)p;
    os_mutex_lock(&s.lock);
    if (!s.started) start(s);
    // What came, to the holder.
    if (s.rx_len && io.pin_cap) {
        u32 n = s.rx_len < io.pin_cap ? s.rx_len : io.pin_cap;
        memcpy(io.pin, s.rx, n);
        memmove(s.rx, s.rx + n, s.rx_len - n);
        s.rx_len -= n;
        io.pin_made = n;
    }
    if (s.ready && !s.err) {
        receive(s);
        // The holder's plaintext to the connection, while what is under way is short of kTxMost.
        if (!s.shut_queued && io.pout_len && s.tx_inflight < kTxMost) {
            u32 n = io.pout_len < kTxMost - s.tx_inflight ? io.pout_len : kTxMost - s.tx_inflight;
            dispatch_data_t d = dispatch_data_create(io.pout, n, nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT); // copied
            if (d) { // refused: nothing taken, and the holder's bytes go at a later step
                s.tx_inflight += n;
                session_retain(&s);
                Session* sp = &s;
                nw_connection_send(s.conn, d, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, false, ^(nw_error_t e) {
                    os_mutex_lock(&sp->lock);
                    sp->tx_inflight -= n;
                    if (e && !sp->err) sp->err = error_of(e);
                    bool cancel = sp->cancel_when_sent && !sp->tx_inflight;
                    if (cancel) sp->cancel_when_sent = false;
                    poke(*sp);
                    os_mutex_unlock(&sp->lock);
                    if (cancel) nw_connection_cancel(sp->conn); // net's end came first: the close now its bytes are out
                    session_release(sp);
                });
                dispatch_release(d);
                io.pout_used = n;
            }
        }
        // This end's close. Network.framework's TLS has no half-close: a final send completes,
        // and the peer sees nothing until the connection is cancelled, in either version. So
        // the shut is held, said sent once what was handed over has gone, and the end goes to
        // the peer with the close (end's cancel, which is graceful: close_notify, then TCP's).
        if (io.shut && !s.shut_queued && io.pout_used == io.pout_len) {
            s.shut_queued = true;
            static u32 said = 0;
            if (!atomic_exchange(&said, 1u, MO_RELAXED))
                KV_INFO("net_tls", "TLS %s %s: Network.framework has no half-close; this end's close goes with the stream's close",
                        s.server ? "from" : "to", s.who);
        }
        if (s.shut_queued && !s.tx_inflight) s.shut_done = true;
    }
    if (s.ready) *flags |= kNetTlsUp;
    if (s.shut_done && !s.shut_said) { s.shut_said = true; *flags |= kNetTlsShutSent; }
    if (s.rx_end && !s.rx_len && !s.end_said) { s.end_said = true; *flags |= kNetTlsPeerEnd; }
    // An error after the plaintext before it: the holder has all of that first.
    i32 err = s.rx_len ? 0 : s.err;
    if (err && s.end_said && err == Err::Reset) err = 0; // the connection gone after the peer's close: an end, not a failure
    os_mutex_unlock(&s.lock);
    return err;
}

void info(void* p, NetConnInfo* out) {
    Session& s = *(Session*)p;
    os_mutex_lock(&s.lock);
    out->tls_version = s.got.tls_version;
    memcpy(out->cipher, s.got.cipher, sizeof out->cipher);
    memcpy(out->alpn, s.got.alpn, sizeof out->alpn);
    memcpy(out->peer_sha256, s.got.peer_sha256, 32);
    if (s.got.peer.family != NetFamily::None) out->peer = s.got.peer;
    if (s.got.local.family != NetFamily::None) out->local = s.got.local;
    os_mutex_unlock(&s.lock);
}

void end(void* p) {
    Session* s = (Session*)p;
    os_mutex_lock(&s->lock);
    s->alive = false; // no wake after this
    // What was handed over goes first: with sends under way the cancel waits for them (the
    // last one's completion cancels), for 5 s at most.
    bool wait = s->started && s->tx_inflight && !s->err;
    s->cancel_when_sent = wait;
    os_mutex_unlock(&s->lock);
    if (!wait) nw_connection_cancel(s->conn);
    else {
        session_retain(s);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), queue(), ^{
            os_mutex_lock(&s->lock);
            bool still = s->cancel_when_sent;
            s->cancel_when_sent = false;
            os_mutex_unlock(&s->lock);
            if (still) nw_connection_cancel(s->conn);
            session_release(s);
        });
    }
    session_release(s);
}

// ---- Listeners ---------------------------------------------------------------------------

constexpr u32 kWaitingMost = 128; // connections the listener has that net has not taken

struct Listener {
    u32             refs;   // atomic: net's, and the state handler's
    OsMutex         lock;
    Ctx*            ctx;
    nw_listener_t   l;
    NetTlsWake      wake;
    bool            alive;
    bool            ready, failed;
    i32             err;
    u32             backlog;
    OsEvent         bound;  // set at ready or failed: listen() waits for it
    nw_connection_t waiting[kWaitingMost];
    u32             waiting_count;
};

void listener_release(Listener* l) {
    if (atomic_sub_fetch(&l->refs, 1u, MO_ACQ_REL)) return;
    for (u32 i = 0; i < l->waiting_count; ++i) { nw_connection_cancel(l->waiting[i]); nw_release(l->waiting[i]); }
    if (l->l) nw_release(l->l);
    ctx_release(l->ctx);
    os_event_destroy(&l->bound);
    os_mutex_destroy(&l->lock);
    l->~Listener();
    mem_free(l);
}

void* listen(void* ctx, u16 port, NetScope scope, const NetAddr& at, u32 backlog, NetTlsWake wake, NetTlsBound* out, i32* err) {
    Ctx* c = (Ctx*)ctx;
    Listener* l = mem_new<Listener>();
    if (!l) { *err = Err::NoMemory; return nullptr; }
    l->refs = 1;
    os_mutex_init(&l->lock);
    os_event_init(&l->bound);
    l->ctx = c;
    ctx_retain(c);
    l->wake = wake;
    l->alive = true;
    l->backlog = backlog && backlog < kWaitingMost ? backlog : kWaitingMost;
    nw_parameters_t p = parameters(c, nullptr, nullptr, true);
    nw_parameters_set_reuse_local_address(p, true);
    if (at.family != NetFamily::None) {
        nw_endpoint_t ep = to_endpoint(at);
        nw_parameters_set_local_endpoint(p, ep);
        nw_release(ep);
        l->l = nw_listener_create(p);
    } else {
        // Both families at one port: on the loopback interface alone for Loopback.
        if (scope == NetScope::Loopback) nw_parameters_set_required_interface_type(p, nw_interface_type_loopback);
        char text[8];
        format(text, sizeof text, "%u", (unsigned)port);
        l->l = port ? nw_listener_create_with_port(text, p) : nw_listener_create(p);
    }
    nw_release(p);
    if (!l->l) {
        *err = Err::Invalid;
        listener_release(l);
        return nullptr;
    }
    atomic_add_fetch(&l->refs, 1u, MO_RELAXED); // the state handler's, until cancelled
    Listener* lp = l;
    nw_listener_set_queue(l->l, queue());
    nw_listener_set_state_changed_handler(l->l, ^(nw_listener_state_t st, nw_error_t e) {
        os_mutex_lock(&lp->lock);
        if (st == nw_listener_state_ready) { lp->ready = true; os_event_set(&lp->bound); }
        else if (st == nw_listener_state_failed || (st == nw_listener_state_waiting && e)) {
            if (!lp->failed) { lp->failed = true; lp->err = e ? error_of(e) : (i32)Err::Io; os_event_set(&lp->bound); }
        }
        os_mutex_unlock(&lp->lock);
        if (st == nw_listener_state_cancelled) listener_release(lp);
    });
    nw_listener_set_new_connection_handler(l->l, ^(nw_connection_t conn) {
        os_mutex_lock(&lp->lock);
        if (lp->alive && lp->waiting_count < lp->backlog) {
            nw_retain(conn);
            lp->waiting[lp->waiting_count++] = conn;
            if (lp->wake.fn) lp->wake.fn(lp->wake.user);
        } else nw_connection_cancel(conn); // closed, or the backlog full: turned away
        os_mutex_unlock(&lp->lock);
    });
    nw_listener_start(l->l);
    bool said = os_event_wait(&l->bound, 5.0);
    os_mutex_lock(&l->lock);
    bool ok = said && l->ready && !l->failed;
    i32 why = l->failed ? l->err : (i32)Err::TimedOut;
    os_mutex_unlock(&l->lock);
    if (!ok) {
        *err = why;
        os_mutex_lock(&l->lock);
        l->alive = false;
        os_mutex_unlock(&l->lock);
        nw_listener_cancel(l->l);
        listener_release(l);
        return nullptr;
    }
    out->port = nw_listener_get_port(l->l);
    out->families = at.family == NetFamily::V4 ? kNetV4 : at.family == NetFamily::V6 ? kNetV6 : (u8)(kNetV4 | kNetV6);
    return l;
}

void* accept(void* listener, NetTlsWake wake, NetAddr* peer) {
    Listener* l = (Listener*)listener;
    os_mutex_lock(&l->lock);
    nw_connection_t conn = nullptr;
    if (l->waiting_count) {
        conn = l->waiting[0];
        memmove(l->waiting, l->waiting + 1, (l->waiting_count - 1) * sizeof l->waiting[0]);
        --l->waiting_count;
    }
    os_mutex_unlock(&l->lock);
    if (!conn) return nullptr;
    Session* s = session_new(l->ctx, true);
    if (!s) { // turned away: the peer sees its connection closed
        nw_connection_cancel(conn);
        nw_release(conn);
        return nullptr;
    }
    s->wake = wake;
    s->conn = conn; // the reference the listener's list held
    nw_endpoint_t ep = nw_connection_copy_endpoint(conn);
    *peer = from_endpoint(ep);
    if (ep) nw_release(ep);
    char addr[kNetAddrText];
    net_addr_format(*peer, addr, sizeof addr);
    format(s->who, sizeof s->who, "%s", addr);
    return s;
}

void listen_close(void* listener) {
    Listener* l = (Listener*)listener;
    os_mutex_lock(&l->lock);
    l->alive = false;
    l->wake = NetTlsWake{};
    os_mutex_unlock(&l->lock);
    nw_listener_cancel(l->l);
    listener_release(l);
}

void describe(char* out, u32 cap) {
    format(out, cap, "Network.framework; the system's roots: the keychain's trust settings and the system store");
}

constinit const NetTlsBackend k_network = {
    "network", ctx_make, ctx_free, nullptr, step, info, end, describe,
    true, open, listen, accept, listen_close,
};

} // namespace

const NetTlsBackend* net_tls_os() { return &k_network; }
void net_tls_library_names(const char*, const char*) {} // Linux's: Apple's TLS is the OS's, always there

} // namespace kv
#endif
