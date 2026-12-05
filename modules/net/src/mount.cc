// Korvid net: `/net` in the CLI's tree (net slice 2, N21). What the net thread has, where a
// person looks for it; nothing is writable.
//
//   ls /net/conns          4   example.com:443 [2606:4700::1]  up 12.4 s  in 1.2 MB  out 340 B  opened by updater
//   ls /net/listeners      1   IPv4 and IPv6 port 4000  3 accepted, 0 waiting  opened by cli
//   ls /net/requests       9   connect api.example.com:443  0.31 s of 30  asked by updater
//   print /net/stats       the thread's wakes, passes and time; the main thread's wakes and
//                          pumps; lookups, connects, bytes; refusals; TLS's handshakes
//   print /net/tls         the backend, its library, the system's roots, the contexts held
//
// Everything is read on the main thread: the records net keeps there, a connection's info
// (written before its stream was handed over) and counters the thread keeps as atomics.
#include "net_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/cli.h"
#include "korvid/core/format.h"
#include "korvid/core/sha256.h"
#include "korvid/core/time.h"
#include "korvid/platform/module.h"
#include <stdlib.h>
#include <string.h>

namespace kv {

namespace {

// 340 B, 12.0 KB, 1.2 MB, 3.4 GB.
void size_text(u64 n, char* out, u32 cap) {
    if (n < 1024) format(out, cap, "%llu B", (unsigned long long)n);
    else if (n < (1ull << 20)) format(out, cap, "%.1f KB", (f64)n / 1024.0);
    else if (n < (1ull << 30)) format(out, cap, "%.1f MB", (f64)n / (1024.0 * 1024.0));
    else format(out, cap, "%.1f GB", (f64)n / (1024.0 * 1024.0 * 1024.0));
}

NetState* state_of(CliContext& ctx, IoQueue** q = nullptr) {
    IoQueue* io = ctx.engine ? platform_io(*ctx.engine) : nullptr;
    if (q) *q = io;
    return io ? net_state(*io) : nullptr;
}

// The streams still live: stale ones (closed by their holders) are dropped here.
void prune(NetState& s, IoQueue& q) {
    for (u32 i = 0; i < s.open_streams.len;) {
        IoStreamInfo si;
        if (q.stream_info(s.open_streams[i].h, &si)) { ++i; continue; }
        s.open_streams[i] = s.open_streams.last();
        s.open_streams.pop();
    }
}

void conn_line(IoQueue& q, const NetRecord& r, char* out, u32 cap) {
    NetConnInfo info;
    IoStreamInfo si;
    net_conn_info(q, r.h, &info);
    q.stream_info(r.h, &si);
    char peer[kNetAddrText], bare[kNetAddrText], in[32], outb[32];
    net_addr_format(info.peer, peer, sizeof peer);
    net_addr_format(info.peer, bare, sizeof bare, false);
    size_text(si.bytes_in, in, sizeof in);
    size_text(si.bytes_out, outb, sizeof outb);
    bool named = info.host[0] && strcmp(info.host, peer) && strcmp(info.host, bare);
    char tls[96] = "";
    if (info.tls_version >= 0x0301)
        format(tls, sizeof tls, "  tls1.%u %s%s%s", (unsigned)(info.tls_version - 0x0301), info.cipher, info.alpn[0] ? " " : "", info.alpn);
    format(out, cap, "%s%s%s%s%s  up %.1f s  in %s  out %s%s  opened by %s", named ? info.host : peer, named ? " [" : "", named ? peer : "",
           named ? "]" : "", tls, time_now() - r.began, in, outb, si.closed ? "  over" : si.ended ? "  ended" : "", net_module_name(r.by));
}

void listener_line(const NetListenSlot& slot, char* out, u32 cap) {
    const NetListen* l = slot.l;
    const bool v4 = (l->l.families & kNetV4) != 0, v6 = (l->l.families & kNetV6) != 0;
    char tls[96] = "";
    if (l->tls_ctx)
        format(tls, sizeof tls, " tls%s  %u handshaking, %llu failed,", l->require_peer ? " (require peer)" : "", atomic_load(&l->handshaking, MO_RELAXED),
               (unsigned long long)atomic_load(&l->handshakes_failed, MO_RELAXED));
    format(out, cap, "%s%s%s port %u%s  %llu accepted, %u waiting  opened by %s", v4 ? "IPv4" : "", v4 && v6 ? " and " : "", v6 ? "IPv6" : "",
           l->l.port, tls, (unsigned long long)atomic_load(&l->accepted, MO_RELAXED), atomic_load(&l->untaken, MO_RELAXED), net_module_name(slot.by));
}

void request_line(const NetRecord& r, char* out, u32 cap) {
    f64 age = time_now() - r.began;
    if (r.seconds > 0.0) format(out, cap, "%s  %.2f s of %.0f  asked by %s", r.what, age, r.seconds, net_module_name(r.by));
    else format(out, cap, "%s  %.2f s  asked by %s", r.what, age, net_module_name(r.by));
}

// The node `rel` names: kind ("conns", "listeners", "requests") and the handle's index.
bool parse(const char* rel, const char* kind, u32* index) {
    usize n = strlen(kind);
    if (strncmp(rel, kind, n) != 0 || rel[n] != '/' || !rel[n + 1]) return false;
    char* end = nullptr;
    unsigned long v = strtoul(rel + n + 1, &end, 10);
    if (!end || *end) return false;
    *index = (u32)v;
    return true;
}

} // namespace

void net_mount_list(CliContext& ctx, const char* dir, CliEmitFn emit, void* user) {
    CliTree tree{dir, emit, user};
    tree.add("conns", true, "");
    tree.add("listeners", true, "");
    tree.add("requests", true, "");
    IoQueue* q = nullptr;
    NetState* s = state_of(ctx, &q);
    tree.add("stats", false, s ? (s->started ? "the net thread running" : "no thread: nothing asked yet") : "net is not attached");
    tree.add("tls", false, net_tls_backend_name() ? net_tls_backend_name() : "no TLS backend: net_tls is not linked");
    if (!s) return;
    prune(*s, *q);
    char name[48], text[400];
    for (const NetRecord& r : s->open_streams) {
        if (!tree.more) return;
        format(name, sizeof name, "conns/%u", r.h.index());
        conn_line(*q, r, text, sizeof text);
        tree.add(name, false, text);
    }
    if (s->listen_pool)
        for (u32 i = 0; i < s->listen_pool->len && tree.more; ++i) {
            if (!s->listen_pool->is_alive(i)) continue;
            format(name, sizeof name, "listeners/%u", i);
            listener_line(s->listen_pool->items[i], text, sizeof text);
            tree.add(name, false, text);
        }
    for (const NetRecord& r : s->open_requests) {
        if (!tree.more) return;
        format(name, sizeof name, "requests/%u", r.h.index());
        request_line(r, text, sizeof text);
        tree.add(name, false, text);
    }
}

bool net_mount_describe(CliContext& ctx, const char* rel) {
    IoQueue* q = nullptr;
    NetState* s = state_of(ctx, &q);
    if (!s) return false;
    char text[400];
    u32 index = 0;
    if (!strcmp(rel, "stats")) {
        NetStats st;
        net_stats(*q, &st);
        char in[32], out[32];
        size_text(st.bytes_in, in, sizeof in);
        size_text(st.bytes_out, out, sizeof out);
        ctx.print("the net thread  %s", st.thread ? "running" : "not started: nothing asked yet");
        ctx.print("  passes   %llu, asleep %llu times, %.3f s busy", (unsigned long long)st.passes, (unsigned long long)st.sleeps, st.busy_seconds);
        ctx.print("  woken    %llu times by the main thread (at most once a sleep)", (unsigned long long)st.main_wakes);
        ctx.print("the main thread");
        ctx.print("  pumps    %llu, %llu of them with something to collect (the rest: one atomic read)", (unsigned long long)s->pumps,
                  (unsigned long long)s->pumps_collected);
        ctx.print("  requests %llu asked, %llu completed, %u out", (unsigned long long)st.requests, (unsigned long long)st.completed, s->open_requests.len);
        ctx.print("lookups    %llu, %llu failed, %llu cancelled; %llu running, %llu waiting", (unsigned long long)st.lookups,
                  (unsigned long long)st.lookups_failed, (unsigned long long)st.lookups_cancelled, (unsigned long long)st.lookups_running,
                  (unsigned long long)st.lookups_waiting);
        ctx.print("connects   %llu, %llu failed; %llu open", (unsigned long long)st.connects, (unsigned long long)st.connects_failed, (unsigned long long)st.conns_open);
        ctx.print("listeners  %llu, %llu accepted", (unsigned long long)st.listeners, (unsigned long long)st.accepted);
        ctx.print("bytes      %s in, %s out", in, out);
        prune(*s, *q);
        u64 refused = 0;
        for (const NetRecord& r : s->open_streams) { IoStreamInfo si; if (q->stream_info(r.h, &si)) refused += si.refused; }
        ctx.print("refused    %llu writes, on the streams open now", (unsigned long long)refused);
        ctx.print("tls        %llu handshakes, %llu failed; %.1f ms each on average, the longest %.1f ms; %llu filter steps, %llu of them off the net thread",
                  (unsigned long long)st.handshakes, (unsigned long long)st.handshakes_failed, st.handshakes ? st.handshake_seconds * 1e3 / (f64)st.handshakes : 0.0,
                  st.handshake_longest * 1e3, (unsigned long long)st.tls_steps, (unsigned long long)st.tls_steps_elsewhere);
        ctx.print("  longest pass %.3f ms", st.longest_pass * 1e3);
        if (st.handshake_thread)
            ctx.print("the handshake thread  running: %llu passes, %.3f s busy, the longest %.3f ms", (unsigned long long)st.hs_passes, st.hs_busy_seconds,
                      st.hs_longest_pass * 1e3);
        else ctx.print("the handshake thread  not started: no TLS connection yet, or Inline");
        return true;
    }
    if (!strcmp(rel, "tls")) {
        const NetTlsBackend* b = net_tls_backend();
        if (!b) { ctx.print("no TLS backend: name net_tls in the program's modules"); return true; }
        NetStats st;
        net_stats(*q, &st);
        char about[400] = "";
        if (b->describe) b->describe(about, sizeof about);
        ctx.print("backend    %s%s%s", b->name, about[0] ? ", " : "", about);
        ctx.print("contexts   %llu held, one for each distinct NetTls", (unsigned long long)st.tls_contexts);
        return true;
    }
    if (!strcmp(rel, "conns")) { prune(*s, *q); ctx.print("%u connections", s->open_streams.len); return true; }
    if (!strcmp(rel, "requests")) { ctx.print("%u requests out", s->open_requests.len); return true; }
    if (!strcmp(rel, "listeners")) { ctx.print("%u listeners", s->listen_pool ? s->listen_pool->live : 0); return true; }
    if (parse(rel, "conns", &index)) {
        prune(*s, *q);
        for (const NetRecord& r : s->open_streams) {
            if (r.h.index() != index) continue;
            kv_handle_describe(r.h.bits, text, sizeof text);
            ctx.print("%s", text);
            conn_line(*q, r, text, sizeof text);
            ctx.print("  %s", text);
            NetConnInfo info;
            IoStreamInfo si;
            net_conn_info(*q, r.h, &info);
            q->stream_info(r.h, &si);
            char local[kNetAddrText];
            net_addr_format(info.local, local, sizeof local);
            ctx.print("  local    %s", local);
            ctx.print("  took     lookup %.3f s, connect %.3f s%s", info.lookup_seconds, info.connect_seconds, info.tls_version ? "" : "; plain TCP");
            if (info.tls_version >= 0x0301) {
                char fp[65];
                sha256_hex(info.peer_sha256, fp);
                ctx.print("  tls      1.%u %s%s%s, the handshake %.3f s", (unsigned)(info.tls_version - 0x0301), info.cipher, info.alpn[0] ? ", alpn " : "",
                          info.alpn, info.handshake_seconds);
                ctx.print("  name     %s", info.server_name[0] ? info.server_name : "(an address: checked against the certificate's IP entries)");
                ctx.print("  peer     certificate sha256 %s", info.peer_sha256[0] || info.peer_sha256[31] ? fp : "(none)");
            }
            ctx.print("  queues   in %u of %u (high %u), out %u of %u (high %u); %llu writes refused", si.in_queued, si.in_limit, si.in_high,
                      si.out_queued, si.out_limit, si.out_high, (unsigned long long)si.refused);
            return true;
        }
        return false;
    }
    if (parse(rel, "listeners", &index)) {
        if (!s->listen_pool || !s->listen_pool->is_alive(index)) return false;
        kv_handle_describe(s->listen_pool->handle_at(index).bits, text, sizeof text);
        ctx.print("%s", text);
        listener_line(s->listen_pool->items[index], text, sizeof text);
        ctx.print("  %s", text);
        return true;
    }
    if (parse(rel, "requests", &index)) {
        for (const NetRecord& r : s->open_requests) {
            if (r.h.index() != index) continue;
            kv_handle_describe(r.h.bits, text, sizeof text);
            ctx.print("%s", text);
            request_line(r, text, sizeof text);
            ctx.print("  %s", text);
            return true;
        }
        return false;
    }
    return false;
}

} // namespace kv
