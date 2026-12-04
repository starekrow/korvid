// net's provider, thread and lookups (net slice 2 M2, N13, N15): no thread until a request;
// a name converted by idna on the thread and a refusal a completion; literals and localhost
// without a resolver; 4 at once and the rest in priority order; cancel, deadline, drain;
// the tick never waits. Behind the thread stands the test's answer (NetSeams), held back
// as a slow resolver would; one real name is asked of the OS's and logged, not judged.
// Each case runs on the thread and Inline.
#include "korvid/net/net.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

// What the resolver was asked, in order (the net thread writes; the test reads after the
// completions, which the queue's lock orders).
struct Asked { u32 count; char hosts[64][32]; };

// The test's resolver: `slow.test` after 0.3 s, `never.test` (and `never-*`) after 60,
// `two.test` at once with an address of each family, everything else NoName.
i32 answer(void* user, const char* host, u16 port, NetFamily, NetAddrs* out, f64* after) {
    Asked& asked = *(Asked*)user;
    if (asked.count < 64) format(asked.hosts[asked.count], sizeof asked.hosts[0], "%s", host);
    ++asked.count;
    if (!strncmp(host, "never-", 6)) host = "never.test";
    if (!strcmp(host, "blocks.test")) { IoStat st; io_stat_file("/", &st); } // a blocking call on the net thread
    *out = NetAddrs{};
    if (!strcmp(host, "two.test") || !strcmp(host, "slow.test") || !strcmp(host, "never.test")) {
        NetAddr a;
        net_addr_parse("192.0.2.7", &a, port);
        out->at[out->count++] = a;
        net_addr_parse("2001:db8::7", &a, port);
        out->at[out->count++] = a;
        if (!strcmp(host, "slow.test")) *after = 0.3;
        if (!strcmp(host, "never.test")) *after = 60.0;
        return 0;
    }
    if (!strcmp(host, "xn--bcher-kva.test")) { // idna's form of bücher.test
        net_addr_parse("192.0.2.8", &out->at[0], port);
        out->count = 1;
        return 0;
    }
    return Err::NoName;
}

Handle lookup(IoQueue& q, const char* host, f64 seconds = 10.0, IoPriority prio = IoPriority::Normal, const void* owner = nullptr, u64 user = 0) {
    NetLookupRequest r;
    r.host = host;
    r.port = 443;
    r.seconds = seconds;
    r.priority = prio;
    r.owner = owner;
    r.user = user;
    return net_lookup(q, r);
}

// Pumps until the request is no longer pending; its completion taken. False at the time.
bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0005); }
    return q.take(h, out);
}

void run(TestCtx& c, NetBackend backend) {
    const char* name = backend == NetBackend::Inline ? "inline" : "thread";
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync));
    KV_CHECK(c, net_attach(q, nullptr, 8, backend) && net_attached(q));
    KV_CHECK(c, !net_attach(q, nullptr)); // once a queue
    NetStats st;
    KV_CHECK(c, net_stats(q, &st) && !st.thread && st.passes == 0); // nothing until a request
    static Asked asked;
    asked = Asked{};
    NetSeams seams;
    seams.answer = answer;
    seams.user = &asked;
    net_set_seams(q, seams);

    // Literals and localhost: answered without a resolver (the seam is not asked).
    IoCompletion done;
    NetAddrs a;
    Handle h = lookup(q, "127.0.0.1");
    KV_CHECK(c, !h.is_null() && q.is_pending(h)); // nothing completes inline, even this
    KV_CHECK(c, wait_for(q, h, &done) && net_lookup_result(done, &a) && a.count == 1 && a.at[0].port == 443 && a.at[0].is_loopback());
    done.bytes.free();
    KV_CHECK(c, wait_for(q, lookup(q, "::1"), &done) && net_lookup_result(done, &a) && a.count == 1 && a.at[0].family == NetFamily::V6);
    done.bytes.free();
    KV_CHECK(c, wait_for(q, lookup(q, "localhost"), &done) && net_lookup_result(done, &a) && a.count == 2);
    done.bytes.free();
    KV_CHECK(c, asked.count == 0);
    KV_CHECK(c, net_stats(q, &st) && st.thread == (backend != NetBackend::Inline));

    // The seam's answer; a name the seam does not know; a literal with a port, refused.
    KV_CHECK(c, wait_for(q, lookup(q, "TWO.test"), &done) && net_lookup_result(done, &a) && a.count == 2 && asked.count == 1 && !strcmp(asked.hosts[0], "two.test")); // lower-cased by idna
    done.bytes.free();
    KV_CHECK(c, wait_for(q, lookup(q, "nowhere.test"), &done) && done.status == IoStatus::Failed && done.error == Err::NoName && !net_lookup_result(done, &a));
    KV_CHECK(c, wait_for(q, lookup(q, "127.0.0.1:80"), &done) && done.status == IoStatus::Failed && done.error == Err::Invalid);

    // A name beyond ASCII goes through idna: this test links its rules and no table, so a
    // name that needs one is refused in idna's words; one idna maps is looked up as DNS has it.
    KV_CHECK(c, wait_for(q, lookup(q, "b\xC3\xBC" "cher.test"), &done) && done.status == IoStatus::Failed && done.error == Err::NotSupported);
    KV_CHECK(c, wait_for(q, lookup(q, "a b.test"), &done) && done.status == IoStatus::Failed && done.error == Err::Invalid);

    // A blocking call on the net thread warns (a dev or debug build), once for each call.
    u32 warned = io_blocking_warnings();
    KV_CHECK(c, wait_for(q, lookup(q, "blocks.test"), &done) && wait_for(q, lookup(q, "blocks.test"), &done));
#if KV_DEV
    KV_CHECK(c, io_blocking_warnings() == warned + (backend == NetBackend::Thread && warned == 0 ? 1u : 0u));
#else
    KV_CHECK(c, io_blocking_warnings() == warned);
#endif

    // The tick does not wait: a slow answer's request returns at once, and pumps are short.
    f64 t0 = time_now();
    Handle slow = lookup(q, "slow.test");
    f64 longest = 0.0;
    while (q.is_pending(slow) && time_now() - t0 < 5.0) {
        f64 p0 = time_now();
        q.pump();
        f64 took = time_now() - p0;
        if (took > longest) longest = took;
        time_sleep(0.001);
    }
    f64 total = time_now() - t0;
    KV_CHECK(c, q.take(slow, &done) && done.status == IoStatus::Done && total >= 0.28 && total < 2.0);
    KV_CHECK(c, longest < 0.05);
    done.bytes.free();
    KV_INFO("test", "%s: a 0.3 s answer took %.3f s; the longest pump %.3f ms", name, total, longest * 1000.0);

    // Four at once; the rest wait, and the highest priority starts first: four held fill
    // the slots, two low and one high wait, and the four are cancelled.
    Handle hold[4];
    for (u32 i = 0; i < 4; ++i) hold[i] = lookup(q, "never.test");
    f64 t1 = time_now();
    while (time_now() - t1 < 2.0 && (!net_stats(q, &st) || st.lookups_running < 4)) { q.pump(); time_sleep(0.001); }
    Handle low1 = lookup(q, "never-low1.test", 10.0, IoPriority::Low);
    Handle low2 = lookup(q, "never-low2.test", 10.0, IoPriority::Low);
    Handle high = lookup(q, "never-high.test", 10.0, IoPriority::High);
    while (time_now() - t1 < 2.0 && (!net_stats(q, &st) || st.lookups_waiting < 3)) { q.pump(); time_sleep(0.001); }
    KV_CHECK(c, net_stats(q, &st) && st.lookups_running == 4 && st.lookups_waiting == 3);
    u32 before = asked.count;
    for (Handle hh : hold) q.cancel(hh);
    for (Handle hh : hold) { KV_CHECK(c, wait_for(q, hh, &done) && done.status == IoStatus::Cancelled); }
    while (time_now() - t1 < 2.0 && (!net_stats(q, &st) || st.lookups_running < 3)) { q.pump(); time_sleep(0.001); }
    KV_CHECK(c, asked.count == before + 3 && !strcmp(asked.hosts[before], "never-high.test"));
    const Handle queued[3] = {low1, low2, high};
    for (Handle hh : queued) { q.cancel(hh); KV_CHECK(c, wait_for(q, hh, &done) && done.status == IoStatus::Cancelled); }

    // Cancel: one running, one waiting; each completes Cancelled.
    Handle r1 = lookup(q, "never.test");
    Handle w[4];
    for (u32 i = 0; i < 4; ++i) w[i] = lookup(q, "never.test");
    q.pump();
    time_sleep(0.02);
    q.pump();
    KV_CHECK(c, q.cancel(r1) && q.cancel(w[3]));
    KV_CHECK(c, wait_for(q, r1, &done) && done.status == IoStatus::Cancelled);
    KV_CHECK(c, wait_for(q, w[3], &done) && done.status == IoStatus::Cancelled);
    // The deadline: Err::TimedOut, at its time.
    t0 = time_now();
    Handle late = lookup(q, "never.test", 0.2, IoPriority::High);
    KV_CHECK(c, wait_for(q, late, &done) && done.status == IoStatus::Failed && done.error == Err::TimedOut);
    f64 waited = time_now() - t0;
    KV_CHECK(c, waited >= 0.19 && waited < 1.5);
    // drain: the owner's lookups, running or waiting, are cancelled and gone.
    int owner = 0;
    Handle o1 = lookup(q, "never.test", 10.0, IoPriority::Normal, &owner);
    Handle o2 = lookup(q, "never.test", 10.0, IoPriority::Normal, &owner);
    q.drain(&owner);
    KV_CHECK(c, q.pending(&owner) == 0 && !q.is_pending(o1) && !q.is_pending(o2) && q.completions(&owner).len == 0);
    for (u32 i = 0; i < 3; ++i) q.cancel(w[i]);
    for (u32 i = 0; i < 3; ++i) { KV_CHECK(c, wait_for(q, w[i], &done) && done.status == IoStatus::Cancelled); }

    // The wakes: at most one a sleep.
    KV_CHECK(c, net_stats(q, &st));
    if (backend == NetBackend::Thread) KV_CHECK(c, st.main_wakes <= st.sleeps && st.sleeps > 0);
    else KV_CHECK(c, st.main_wakes == 0 && st.sleeps == 0);
    KV_INFO("test", "%s: %llu passes, %llu sleeps, %llu wakes from the main thread, %.3f ms busy", name,
          (unsigned long long)st.passes, (unsigned long long)st.sleeps, (unsigned long long)st.main_wakes, st.busy_seconds * 1000.0);

    // Detached with a lookup out: it completes Cancelled, and nothing is left.
    Handle left = lookup(q, "never.test");
    q.pump();
    net_detach(q);
    KV_CHECK(c, !net_attached(q) && q.take(left, &done) && done.status == IoStatus::Cancelled);
    KV_CHECK(c, q.pending() == 0);
    // Attached again, then freed with one out: IoQueue::free stops it.
    KV_CHECK(c, net_attach(q, nullptr, 8, backend));
    net_set_seams(q, seams);
    lookup(q, "never.test");
    q.pump();
    q.free();
}

} // namespace

void test_lookup(TestCtx& c) {
    c.begin("lookup");
    run(c, NetBackend::Thread);
    run(c, NetBackend::Inline);
    // A real name, of the OS's resolver: logged, not judged (the machine may be offline).
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr));
    IoCompletion done;
    Handle h = lookup(q, "example.com", 5.0);
    f64 t0 = time_now();
    if (wait_for(q, h, &done, 10.0)) {
        NetAddrs a;
        if (net_lookup_result(done, &a)) {
            char text[kNetAddrText];
            net_addr_format(a.at[0], text, sizeof text);
            KV_INFO("test", "example.com: %u addresses in %.3f s, the first %s", a.count, time_now() - t0, text);
        } else KV_INFO("test", "example.com: %s (offline?)", os_error_text(done.error));
        done.bytes.free();
    }
    q.free();
}
