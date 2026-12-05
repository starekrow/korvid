// Korvid net: TLS's part of net (net slice 3): the backend installed, a request's NetTls
// copied into one block on the main thread, and the thread's contexts, one a configuration.
// The filter itself runs in conn.cc, between the socket and the rings.
#include "net_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/hash.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include <new>
#include <string.h>

namespace kv {

namespace {

const NetTlsBackend* g_backend = nullptr;
bool g_every = false;

// The canonical form: each part a presence byte and a length, then its bytes (a string's
// with its NUL), in a fixed order, so two NetTls that say the same thing have the same bytes.
struct Writer {
    u8* at;   // null: only counting
    u32 size = 0;
    void put(const void* p, u32 n) { if (at) memcpy(at + size, p, n); size += n; }
    // A part; returns where its bytes start (in the block), or null when absent.
    const u8* part(const void* p, u32 n, bool present) {
        u8 has = present ? 1 : 0;
        put(&has, 1);
        put(&n, 4);
        const u8* start = at ? at + size : nullptr;
        if (present && n) put(p, n);
        return present ? start : nullptr;
    }
    const char* str(const char* s) { return (const char*)part(s, s ? (u32)strlen(s) + 1 : 0, s != nullptr); }
    Span<const u8> span(Span<const u8> s) {
        const u8* d = part(s.data, s.len, s.len != 0);
        return d ? Span<const u8>(d, s.len) : Span<const u8>();
    }
};

void write_all(Writer& w, const NetTls& in, NetTls* out) {
    u8 head[2] = {(u8)in.trust, (u8)(in.require_peer ? 1 : 0)};
    w.put(head, 2);
    NetTls t;
    t.trust = in.trust;
    t.require_peer = in.require_peer;
    t.server_name = w.str(in.server_name);
    t.roots = w.span(in.roots);
    t.pins = w.span(in.pins);
    t.identity.pkcs12 = w.span(in.identity.pkcs12);
    t.identity.password = w.str(in.identity.password);
    t.identity.stored = w.str(in.identity.stored);
    t.alpn = w.str(in.alpn);
    if (out) *out = t;
}

} // namespace

void net_tls_use(const NetTlsBackend* backend) { atomic_store(&g_backend, backend, MO_RELEASE); }
const NetTlsBackend* net_tls_backend() { return atomic_load(&g_backend, MO_ACQUIRE); }
const char* net_tls_backend_name() {
    const NetTlsBackend* b = net_tls_backend();
    return b ? b->name : nullptr;
}
void net_tls_every_connection(bool on) { atomic_store(&g_every, on, MO_RELEASE); }
bool net_tls_every_connection() { return atomic_load(&g_every, MO_ACQUIRE); }

NetTlsConfig* net_tls_copy(const NetTls* tls, bool server) {
    NetTls plain;
    if (!tls) {
        if (!net_tls_every_connection()) return nullptr;
        tls = &plain;
    }
    Writer count{nullptr};
    write_all(count, *tls, nullptr);
    NetTlsConfig* cfg = (NetTlsConfig*)mem_alloc(sizeof(NetTlsConfig) + count.size);
    if (!cfg) return nullptr;
    new (cfg) NetTlsConfig{};
    cfg->bytes = (u8*)(cfg + 1);
    Writer w{cfg->bytes};
    write_all(w, *tls, &cfg->tls);
    cfg->server = server;
    cfg->size = w.size;
    cfg->hash = hash_bytes(cfg->bytes, cfg->size) ^ (server ? 0x9E3779B97F4A7C15ull : 0);
    return cfg;
}

void net_tls_config_free(NetTlsConfig* cfg) {
    if (!cfg) return;
    cfg->~NetTlsConfig();
    mem_free(cfg);
}

void* net_tls_context(NetState& s, NetTlsConfig* cfg, const NetTls** kept, const NetTlsBackend** backend, const char* what, i32* err) {
    *err = 0;
    for (const NetTlsContext& c : s.tls_contexts) {
        const NetTlsConfig& k = *c.cfg;
        if (k.hash != cfg->hash || k.server != cfg->server || k.size != cfg->size || memcmp(k.bytes, cfg->bytes, k.size) != 0) continue;
        net_tls_config_free(cfg);
        *kept = &k.tls;
        *backend = c.backend;
        return c.ctx;
    }
    const NetTlsBackend* b = net_tls_backend();
    if (!b) {
        KV_INFO("net", "%s: TLS asked for, and no TLS backend is installed: name net_tls in the program's modules", what);
        net_tls_config_free(cfg);
        *err = Err::NoTls;
        return nullptr;
    }
    void* ctx = b->context(cfg->tls, cfg->server, err);
    if (!ctx) {
        if (!*err) *err = Err::NoTls;
        KV_INFO("net", "%s: TLS (%s): %s", what, b->name, os_error_text(*err));
        net_tls_config_free(cfg);
        return nullptr;
    }
    s.tls_contexts.push(NetTlsContext{cfg, ctx, b});
    atomic_add_fetch(&s.stats.tls_contexts, (u64)1, MO_RELAXED);
    *kept = &cfg->tls;
    *backend = b;
    return ctx;
}

void net_tls_contexts_free(NetState& s) {
    for (NetTlsContext& c : s.tls_contexts) {
        if (c.backend->context_free) c.backend->context_free(c.ctx);
        net_tls_config_free(c.cfg);
    }
    atomic_store(&s.stats.tls_contexts, (u64)0, MO_RELAXED);
    s.tls_contexts.free();
}

} // namespace kv
