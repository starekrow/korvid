#include "korvid/core/path.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/phase.h"
#include "korvid/core/format.h"
#include "korvid/core/os_process.h"
#include "korvid/core/sha256.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h> // symlink
#endif

namespace {

struct Files { kv::LocalPath dir; char a[256], b[256], missing[256]; };

kv::u32 wait_for(kv::IoQueue& q, kv::u32 count) {
    for (kv::u32 i = 0; i < 2000 && q.completions().len < count; ++i) { q.pump(); kv::time_sleep(0.001); }
    return q.completions().len;
}

const kv::IoCompletion* by_user(const kv::IoQueue& q, kv::u64 user) {
    for (const kv::IoCompletion& c : q.completions()) if (c.user == user) return &c;
    return nullptr;
}

// The whole contract, on whichever backend the queue chose.
void test_backend(kv::TestCtx& c, const Files& f, kv::IoBackend backend) {
    using namespace kv;
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 64, backend) && q.kind != 0);
    if (backend == IoBackend::Sync) KV_CHECK(c, strcmp(q.backend_name(), "sync") == 0);

    // Nothing completes inline: submissions are pending until a pump.
    IoRequest ra; ra.path = f.a; ra.user = 1; ra.priority = IoPriority::Low;
    IoRequest rb; rb.path = f.b; rb.user = 2; rb.priority = IoPriority::High;
    IoRequest rm; rm.path = f.missing; rm.user = 3;
    IoRequest rc; rc.path = f.a; rc.user = 4;
    Handle ha = q.read_file(ra), hb = q.read_file(rb), hm = q.read_file(rm), hc = q.read_file(rc);
    KV_CHECK(c, !ha.is_null() && !hb.is_null() && !hm.is_null() && !hc.is_null());
    KV_CHECK(c, q.pending() == 4 && q.completions().len == 0);
    KV_CHECK(c, q.cancel(hc) && !q.cancel(hc));
    KV_CHECK(c, resolve(ha) != nullptr); // the request is a handle like any other

    KV_CHECK(c, wait_for(q, 4) == 4 && q.pending() == 0);
    Span<const IoCompletion> done = q.completions();
    if (backend == IoBackend::Sync) // the synchronous path performs in priority order: High, Normal by submission, Low
        KV_CHECK(c, done[0].user == 2 && done[1].user == 3 && done[2].user == 4 && done[3].user == 1);
    const IoCompletion* cb = by_user(q, 2);
    const IoCompletion* cm = by_user(q, 3);
    const IoCompletion* cc = by_user(q, 4);
    const IoCompletion* ca = by_user(q, 1);
    KV_CHECK(c, cb && cb->status == IoStatus::Done && cb->bytes.size == 0);
    KV_CHECK(c, cm && cm->status == IoStatus::Failed && cm->error != 0);
    KV_CHECK(c, cc && cc->status == IoStatus::Cancelled && cc->bytes.data == nullptr);
    KV_CHECK(c, ca && ca->status == IoStatus::Done && ca->bytes.size == 8 && memcmp(ca->bytes.data, "hello io", 8) == 0);
    KV_CHECK(c, q.reads_done == 2 && q.reads_failed == 1);
    mem_free(cb->bytes.data);
    mem_free(ca->bytes.data);

    // Completions persist across pumps until reaped; reaping retires the request.
    q.pump();
    KV_CHECK(c, q.completions().len == 4 && resolve(ha) != nullptr);
    KV_CHECK(c, q.reap(ha) && !q.reap(ha) && q.completions().len == 3 && resolve(ha) == nullptr);
    KV_CHECK(c, q.reap(hb) && q.reap(hm) && q.reap(hc) && q.completions().len == 0);

    // The queue has no path limit of its own: a name the OS refuses (one of 299 bytes, past
    // the file system's 255) fails at the pump with the OS's error; no path at all is
    // refused up front.
    char too_long[300]; memset(too_long, 'x', sizeof too_long - 1); too_long[sizeof too_long - 1] = 0;
    IoRequest rl; rl.path = too_long; rl.user = 7;
    Handle hl = q.read_file(rl);
    KV_CHECK(c, !hl.is_null() && wait_for(q, 1) == 1 && q.completions()[0].status == IoStatus::Failed && q.completions()[0].error != 0);
    KV_CHECK(c, q.reap(hl));
    IoRequest rn;
    KV_CHECK(c, q.read_file(rn).is_null() && q.stat_file(rn).is_null());

    // A larger file comes back whole, and a cancel while in flight still completes.
    char big_path[256];
    format(big_path, sizeof big_path, "%s/big.bin", f.dir.c_str());
    const u32 big = 3 * 1024 * 1024 + 123;
    {
        u8* buf = (u8*)mem_alloc(big);
        KV_TEST_HAVE(buf);
        for (u32 i = 0; i < big; ++i) buf[i] = (u8)(i * 7 + (i >> 8));
        KV_CHECK(c, io_write_file(big_path, buf, big));
        mem_free(buf);
    }
    IoRequest rbig; rbig.path = big_path; rbig.user = 5;
    IoRequest rcan; rcan.path = big_path; rcan.user = 6;
    Handle hbig = q.read_file(rbig), hcan = q.read_file(rcan);
    q.pump();                 // hands both to the backend
    q.cancel(hcan);           // in flight on the ring, queued nowhere on the sync path (already done)
    KV_CHECK(c, wait_for(q, 2) == 2);
    const IoCompletion* cbig = by_user(q, 5);
    KV_CHECK(c, cbig && cbig->status == IoStatus::Done && cbig->bytes.size == big);
    bool ok = cbig && cbig->bytes.size == big;
    for (u32 i = 0; ok && i < big; i += 4099) ok = ((const u8*)cbig->bytes.data)[i] == (u8)(i * 7 + (i >> 8));
    KV_CHECK(c, ok);
    const IoCompletion* ccan = by_user(q, 6);
    KV_CHECK(c, ccan && (ccan->status == IoStatus::Cancelled || ccan->status == IoStatus::Done));
    if (cbig) mem_free(cbig->bytes.data);
    if (ccan && ccan->bytes.data) mem_free(ccan->bytes.data);
    KV_CHECK(c, q.reap(hbig) && q.reap(hcan));
    io_remove(big_path);

    q.free();
}

} // namespace

void test_io(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io");

    // Two files to read, one with a known payload.
    Files f;
    KV_CHECK(c, io_make_temp_dir("korvid-io", f.dir));
    format(f.a, sizeof f.a, "%s/a.bin", f.dir.c_str());
    format(f.b, sizeof f.b, "%s/b.bin", f.dir.c_str());
    format(f.missing, sizeof f.missing, "%s/nope.bin", f.dir.c_str());
    KV_CHECK(c, io_write_file(f.a, "hello io", 8));
    KV_CHECK(c, io_write_file(f.b, "", 0)); // empty

    test_backend(c, f, IoBackend::Sync);
    test_backend(c, f, IoBackend::Auto); // io_uring where the kernel allows it, sync otherwise

    // What the default picked, for the log.
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 8));
    KV_INFO("test", "io: default backend is %s", q.backend_name());
    q.free();

    io_remove(f.a); io_remove(f.b); io_remove(f.dir.c_str());
}

// The budget: a pump admits reads by bytes, idle reads wait for idle time.
void test_io_budget(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io budget");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-iob", dir));
    char paths[6][256];
    const u32 size = 1024 * 1024;
    u8* buf = (u8*)mem_alloc(size);
    KV_TEST_HAVE(buf);
    memset(buf, 0x5A, size);
    for (u32 i = 0; i < 6; ++i) {
        format(paths[i], sizeof paths[i], "%s/f%u.bin", dir.c_str(), i);
        KV_CHECK(c, io_write_file(paths[i], buf, size));
    }
    mem_free(buf);

    for (u32 pass = 0; pass < 2; ++pass) {
        IoBackend backend = pass == 0 ? IoBackend::Sync : IoBackend::Auto;
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 64, backend));
        q.budget.bytes_per_pump = 2 * size; // two files per pump
        Handle h[6];
        for (u32 i = 0; i < 6; ++i) {
            IoRequest r; r.path = paths[i]; r.user = i;
            r.priority = i >= 4 ? IoPriority::Idle : IoPriority::Normal; // the last two wait for idle time
            h[i] = q.read_file(r);
        }
        q.pump();
        if (!q.ring) KV_CHECK(c, q.completions().len == 2 && q.queued.len == 4);         // sync: two done, the budget stopped it
        else         KV_CHECK(c, q.in_flight + q.completions().len == 2 && q.queued.len == 4); // ring: two admitted
        KV_CHECK(c, q.pumps_capped == 1 || !q.ring);
        for (u32 i = 0; i < 2000 && q.completions().len < 4; ++i) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, q.completions().len == 4 && q.queued.len == 2 && q.pending() == 2); // the idle two never go in a pump
        for (u32 i = 0; i < 20; ++i) q.pump();
        KV_CHECK(c, q.completions().len == 4);
        // Idle time serves them, one file's worth per call here.
        KV_CHECK(c, q.pump_idle(size) == size && q.queued.len == 1);
        KV_CHECK(c, q.pump_idle(size) == size && q.queued.len == 0);
        KV_CHECK(c, q.pump_idle(size) == 0);
        for (u32 i = 0; i < 2000 && q.completions().len < 6; ++i) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, q.completions().len == 6 && q.bytes_submitted == 6 * size && q.idle_bytes == 2 * size);
        for (const IoCompletion& k : q.completions()) { KV_CHECK(c, k.status == IoStatus::Done && k.bytes.size == size); mem_free(k.bytes.data); }
        for (u32 i = 0; i < 6; ++i) q.reap(h[i]);
        q.free();
    }
    for (u32 i = 0; i < 6; ++i) io_remove(paths[i]);
    io_remove(dir.c_str());
}

// Writes: the bytes are copied at submission, the file appears at the pump, a read of it
// gives them back, an empty write makes an empty file, a write into a missing directory
// fails with an errno, and a cancelled write never happens. Both backends.
void test_io_write(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io_write");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-iow", dir));
    char path[300], empty[300], bad[300], gone[300];
    format(path, sizeof path, "%s/save.txt", dir.c_str());
    format(empty, sizeof empty, "%s/empty.txt", dir.c_str());
    format(bad, sizeof bad, "%s/no-such-dir/x.txt", dir.c_str());
    format(gone, sizeof gone, "%s/never.txt", dir.c_str());
    for (u32 pass = 0; pass < 2; ++pass) {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 16, pass == 0 ? IoBackend::Sync : IoBackend::Auto));
        char payload[64];
        format(payload, sizeof payload, "score %u\n", 1200 + pass);
        IoWriteRequest w; w.path = path; w.data = payload; w.size = strlen(payload); w.user = 10;
        IoWriteRequest we; we.path = empty; we.user = 11;
        IoWriteRequest wb; wb.path = bad; wb.data = "x"; wb.size = 1; wb.user = 12;
        IoWriteRequest wg; wg.path = gone; wg.data = "x"; wg.size = 1; wg.user = 13;
        Handle hw = q.write_file(w), he = q.write_file(we), hb = q.write_file(wb), hg = q.write_file(wg);
        memset(payload, 0, sizeof payload); // the queue has its own copy
        KV_CHECK(c, !hw.is_null() && !he.is_null() && !hb.is_null() && !hg.is_null() && q.pending() == 4);
        KV_CHECK(c, q.cancel(hg));
        KV_CHECK(c, wait_for(q, 4) == 4);
        const IoCompletion* cw = by_user(q, 10);
        const IoCompletion* ce = by_user(q, 11);
        const IoCompletion* cb = by_user(q, 12);
        const IoCompletion* cg = by_user(q, 13);
        KV_CHECK(c, cw && cw->status == IoStatus::Done && cw->written == 11 && cw->bytes.data == nullptr);
        KV_CHECK(c, ce && ce->status == IoStatus::Done && ce->bytes.size == 0);
        KV_CHECK(c, cb && cb->status == IoStatus::Failed && cb->error == ENOENT);
        KV_CHECK(c, cg && cg->status == IoStatus::Cancelled);
        KV_CHECK(c, q.writes_done == 2 && q.writes_failed == 1);
        q.reap(hw); q.reap(he); q.reap(hb); q.reap(hg);
        // Read it back through the same queue.
        IoRequest r; r.path = path; r.user = 20;
        Handle hr = q.read_file(r);
        KV_CHECK(c, wait_for(q, 1) == 1);
        const IoCompletion* cr = by_user(q, 20);
        char expect[32];
        format(expect, sizeof expect, "score %u\n", 1200 + pass);
        KV_CHECK(c, cr && cr->status == IoStatus::Done && cr->bytes.size == 11 && memcmp(cr->bytes.data, expect, 11) == 0);
        mem_free(cr->bytes.data);
        q.reap(hr);
        KV_CHECK(c, !io_is_file(gone)); // the cancelled write never happened
        q.free();
    }
    io_remove(path); io_remove(empty); io_remove(dir.c_str());
}

// io_make_dirs: several missing levels at once, a directory already there, a trailing
// slash, and a file in the way (false, at the file and below it).
void test_io_make_dirs(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io_make_dirs");
    char path[400];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-dirs", dir));
    format(path, sizeof path, "%s/a/b/c/d", dir.c_str());  KV_CHECK(c, io_make_dirs(path) && io_is_dir(path));
    format(path, sizeof path, "%s/a/b", dir.c_str());      KV_CHECK(c, io_make_dirs(path) && io_is_dir(path));
    format(path, sizeof path, "%s/a/b/c/d", dir.c_str());  KV_CHECK(c, io_make_dirs(path));
    format(path, sizeof path, "%s/a/e/", dir.c_str());     KV_CHECK(c, io_make_dirs(path) && io_is_dir(path));
    format(path, sizeof path, "%s/a/file", dir.c_str());   KV_CHECK(c, io_write_file(path, "f", 1));
    KV_CHECK(c, !io_make_dirs(path));
    format(path, sizeof path, "%s/a/file/under", dir.c_str()); KV_CHECK(c, !io_make_dirs(path));
    KV_CHECK(c, !io_make_dirs(""));
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// io_remove_tree: a directory with files, hidden ones and an empty directory under it goes
// whole; a link inside it to a directory outside goes as a link, and what it pointed at
// stays. A path that is not there is gone already.
void test_io_remove_tree(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io_remove_tree");
    char path[400];
    LocalPath outside;
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-tree", dir) && io_make_temp_dir("korvid-tree-out", outside));
    const char* const files[] = {"a.txt", ".hidden", "sub/b.txt", "sub/deeper/c.txt", "sub/deeper/.d"};
    format(path, sizeof path, "%s/sub/deeper", dir.c_str()); KV_CHECK(c, io_make_dirs(path));
    format(path, sizeof path, "%s/empty", dir.c_str());      KV_CHECK(c, io_make_dirs(path));
    for (const char* f : files) {
        format(path, sizeof path, "%s/%s", dir.c_str(), f);
        KV_CHECK(c, io_write_file(path, f, strlen(f)));
    }
    char kept[400];
    format(kept, sizeof kept, "%s/kept.txt", outside.c_str());
    KV_CHECK(c, io_write_file(kept, "kept", 4));
#if !defined(_WIN32)
    format(path, sizeof path, "%s/sub/link", dir.c_str());
    KV_CHECK(c, symlink(outside.c_str(), path) == 0);
#endif
    KV_CHECK(c, io_remove_tree(dir.c_str()));
    KV_CHECK(c, !io_is_dir(dir.c_str()));    // gone
    KV_CHECK(c, io_is_file(kept));   // the link's target untouched
    KV_CHECK(c, io_remove_tree(dir.c_str())); // gone already
    KV_CHECK(c, io_remove_tree(outside.c_str()));
    KV_CHECK(c, !io_remove_tree(""));
}

// The blocking calls: a whole file written and read back, with the NUL after it; a file
// written in pieces; what a missing file and a directory give.
void test_io_now(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io_read_file, io_write_file, IoFileWriter");
    char path[300], missing[300];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-now", dir));
    format(path, sizeof path, "%s/a.bin", dir.c_str());
    format(missing, sizeof missing, "%s/none", dir.c_str());
    static u8 bytes[70000];
    for (u32 i = 0; i < sizeof bytes; ++i) bytes[i] = (u8)(i * 7 + 1);
    KV_CHECK(c, io_write_file(path, bytes, sizeof bytes) && io_is_file(path) && !io_is_dir(path));
    IoBytes got;
    KV_CHECK(c, io_read_file(path, &got) && got.size == sizeof bytes && memcmp(got.data, bytes, sizeof bytes) == 0 && got.data[got.size] == 0);
    got.free();
    KV_CHECK(c, got.data == nullptr && got.size == 0);
    i32 err = 0;
    KV_CHECK(c, !io_read_file(missing, &got, nullptr, &err) && err != 0 && got.data == nullptr);
    KV_CHECK(c, !io_read_file(dir.c_str(), &got) || got.size == 0); // a directory: refused, or nothing in it
    got.free();
    IoFileWriter w;
    KV_CHECK(c, w.open(path) && w.print("P6\n%u %u\n", 3u, 2u) && w.write("abc", 3) && w.close());
    KV_CHECK(c, io_read_file(path, &got) && got.size == 10 && memcmp(got.data, "P6\n3 2\nabc", 10) == 0);
    got.free();
    // Synced, then read back at offsets, past the end, and again from the start.
    KV_CHECK(c, w.open(path) && w.write("0123456789", 10) && w.sync() && w.close());
    io_sync_dir(dir.c_str());
    {
        IoFileReader r;
        char buf[8] = {};
        KV_CHECK(c, r.open(path) && r.size == 10);
        KV_CHECK(c, r.read_at(buf, 4, 6) == 4 && !memcmp(buf, "6789", 4) && r.read_at(buf, 4, 10) == 0);
        KV_CHECK(c, r.read_at(buf, 3, 0) == 3 && !memcmp(buf, "012", 3));
        r.close();
        IoFileReader none;
        KV_CHECK(c, !none.open(missing) && none.error != 0 && none.read_at(buf, 1, 0) < 0);
        none.close();
    }
    // Appended to: written at its end, nothing truncated; a file that is not there is not made.
    KV_CHECK(c, w.open_append(path) && w.write("ab", 2) && w.close());
    KV_CHECK(c, io_read_file(path, &got) && got.size == 12 && memcmp(got.data, "0123456789ab", 12) == 0);
    got.free();
    {
        IoFileWriter none;
        KV_CHECK(c, !none.open_append(missing) && none.error == ENOENT);
        none.close();
        KV_CHECK(c, !io_is_file(missing));
    }
    format(missing, sizeof missing, "%s/no/such/dir/x", dir.c_str());
    IoFileWriter bad;
    KV_CHECK(c, !bad.open(missing) && !bad.write("x", 1) && !bad.close() && bad.error != 0);
    KV_CHECK(c, io_write_file(path, "", 0) && io_read_file(path, &got) && got.size == 0 && got.data && got.data[0] == 0);
    got.free();

    // io_read_each and io_copy_file: a file of three pieces and a bit, in order, and a copy
    // with the same bytes and the hash of them.
    {
        const usize n = 3 * 65536 + 5;
        u8* big = (u8*)malloc(n);
        KV_TEST_HAVE(big);
        for (usize i = 0; i < n; ++i) big[i] = (u8)(i * 131 + (i >> 9));
        u8 want[32], got_hash[32];
        sha256(big, n, want);
        format(path, sizeof path, "%s/big.bin", dir.c_str());
        KV_CHECK(c, io_write_file(path, big, n));
        struct Each { u32 pieces; usize bytes; Sha256 h; } each{};
        each.h.init();
        auto piece = [](void* user, const u8* data, usize len) { Each& e = *(Each*)user; ++e.pieces; e.bytes += len; e.h.update(data, len); return true; };
        KV_CHECK(c, io_read_each(path, piece, &each, 65536) && each.pieces == 4 && each.bytes == n);
        each.h.finish(got_hash);
        KV_CHECK(c, memcmp(got_hash, want, 32) == 0);
        u32 calls = 0;
        auto stop = [](void* user, const u8*, usize) { ++*(u32*)user; return false; };
        KV_CHECK(c, io_read_each(path, stop, &calls, 65536) && calls == 1); // stopped, not failed
        char copy[300];
        format(copy, sizeof copy, "%s/copy.bin", dir.c_str());
        memset(got_hash, 0, 32);
        KV_CHECK(c, io_copy_file(path, copy, got_hash) && memcmp(got_hash, want, 32) == 0);
        KV_CHECK(c, io_read_file(copy, &got) && got.size == n && memcmp(got.data, big, n) == 0);
        got.free();
        err = 0;
        KV_CHECK(c, !io_read_each(missing, piece, &each, 0, &err) && err != 0);
        KV_CHECK(c, !io_copy_file(path, missing, nullptr, &err) && err != 0);
        free(big);
    }
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// io_make_dirs as deep as the OS goes (KR15): thirteen levels of 230 bytes, about 3,000
// in all, past the 1,024 it used to copy into; a file in the deepest, and the tree removed.
// Apple's PATH_MAX is 1,024 and its calls refuse a longer path (ENAMETOOLONG), so there the
// levels stop short of it, and one more is refused cleanly.
void test_io_make_dirs_deep(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io_make_dirs_deep");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-deep", dir));
    char deep[3400];
#if defined(__APPLE__)
    constexpr usize kOsPathMax = 1024, kWant = 700;
#else
    constexpr usize kOsPathMax = sizeof deep, kWant = 3000;
#endif
    auto add_level = [&](usize n, u32 level) {
        deep[n++] = '/';
        for (u32 i = 0; i < 230; ++i) deep[n++] = (char)('a' + (level + i) % 26);
        deep[n] = 0;
        return n;
    };
    usize n = (usize)format(deep, sizeof deep, "%s", dir.c_str());
    u32 levels = 0;
    for (; levels < 13 && n + 231 + sizeof "/x.txt" < kOsPathMax; ++levels) n = add_level(n, levels);
    KV_CHECK(c, n > kWant);
#if defined(__APPLE__)
    add_level(n, levels);             // one level past the limit
    KV_CHECK(c, !io_make_dirs(deep)); // refused, not cut short
    deep[n] = 0;
#endif
    KV_CHECK(c, io_make_dirs(deep));
    KV_CHECK(c, io_make_dirs(deep)); // already there
    IoStat st;
    KV_CHECK(c, io_stat_file(deep, &st) && st.is_dir());
    format(deep + n, sizeof deep - n, "/x.txt");
    KV_CHECK(c, io_write_file(deep, "x", 1));
    KV_CHECK(c, !io_make_dirs(deep)); // a file is not a directory
    KV_CHECK(c, io_remove_tree(dir.c_str()));
    KV_CHECK(c, !io_stat_file(dir.c_str(), &st));
}

// Slice 10's queue: a path of 1,000 bytes read and written, the first 64 KB of a 16 MB file
// and ranges past its end, and a stat of a file, a directory and a missing path; under the
// synchronous backend, the ring, and (where the ring has its own stat) the task workers.
void test_io_long_ranged_stat(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io_long_ranged_stat");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-io10", dir));

    // Directories of up to 230 bytes under the temporary one, and a file: 1,000 bytes in all
    // however long the temporary directory is (an iOS Simulator's is 125), under Apple's
    // 1,024 (PATH_MAX).
    char deep[1100];
    usize n = (usize)format(deep, sizeof deep, "%s", dir.c_str());
    constexpr usize kDirEnd = 1000 - (sizeof "/far.txt" - 1);
    for (u32 level = 0; n + 1 < kDirEnd; ++level) {
        deep[n++] = '/';
        usize len = kDirEnd - n < 230 ? kDirEnd - n : 230;
        for (usize i = 0; i < len; ++i) deep[n++] = (char)('a' + (level + i) % 26);
        deep[n] = 0;
    }
    KV_CHECK(c, io_make_dirs(deep));
    char deep_dir[1100];
    memcpy(deep_dir, deep, n + 1);
    n += (usize)format(deep + n, sizeof deep - n, "/%s", "far.txt");
    KV_CHECK(c, n >= 950 && n < 1024);

    // 16 MB with a pattern a range can be checked against.
    char big[300], missing[300];
    format(big, sizeof big, "%s/big.bin", dir.c_str());
    format(missing, sizeof missing, "%s/nothing/here.bin", dir.c_str());
    const usize kBig = 16u << 20;
    {
        u8* buf = (u8*)mem_alloc(kBig);
        KV_TEST_HAVE(buf);
        for (usize i = 0; i < kBig; ++i) buf[i] = (u8)(i * 13 + (i >> 9));
        KV_CHECK(c, io_write_file(big, buf, kBig));
        mem_free(buf);
    }
    auto pattern_ok = [](const IoCompletion* cc, u64 from) {
        if (!cc || !cc->bytes.data) return false;
        for (usize i = 0; i < cc->bytes.size; i += 997) { usize at = (usize)from + i; if (((const u8*)cc->bytes.data)[i] != (u8)(at * 13 + (at >> 9))) return false; }
        return true;
    };

    for (u32 pass = 0; pass < 3; ++pass) {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 32, pass == 0 ? IoBackend::Sync : IoBackend::Auto));
        if (pass == 2) { // the task workers' stat, which Windows, Apple and Android use
            KV_CHECK(c, q.start_tasks(2));
            q.stat_on_tasks = true;
        }

        // The long path: written, read back, and its stat.
        char payload[32];
        usize plen = (usize)format(payload, sizeof payload, "far away %u", pass);
        IoWriteRequest w; w.path = deep; w.data = payload; w.size = plen; w.user = 1;
        Handle hw = q.write_file(w);
        KV_CHECK(c, !hw.is_null() && wait_for(q, 1) == 1);
        const IoCompletion* cw = by_user(q, 1);
        KV_CHECK(c, cw && cw->status == IoStatus::Done && cw->written == plen);
        q.reap(hw);
        IoRequest r; r.path = deep; r.user = 2;
        Handle hr = q.read_file(r);
        KV_CHECK(c, wait_for(q, 1) == 1);
        const IoCompletion* cr = by_user(q, 2);
        KV_CHECK(c, cr && cr->status == IoStatus::Done && cr->bytes.size == plen && memcmp(cr->bytes.data, payload, plen) == 0);
        if (cr) mem_free(cr->bytes.data);
        q.reap(hr);

        // Ranges: the first 64 KB alone, one from the middle, one that runs past the end,
        // one that starts past it, and an offset with no length (to the end).
        IoRequest r1; r1.path = big; r1.length = 64u << 10; r1.user = 10;
        IoRequest r2; r2.path = big; r2.offset = 5000001; r2.length = 12345; r2.user = 11;
        IoRequest r3; r3.path = big; r3.offset = kBig - 100; r3.length = 4096; r3.user = 12;
        IoRequest r4; r4.path = big; r4.offset = kBig + 1; r4.length = 10; r4.user = 13;
        IoRequest r5; r5.path = big; r5.offset = kBig - 7; r5.user = 14;
        IoRequest r6; r6.path = missing; r6.length = 10; r6.user = 15;
        u64 before = q.bytes_submitted;
        Handle h1 = q.read_file(r1), h2 = q.read_file(r2), h3 = q.read_file(r3), h4 = q.read_file(r4), h5 = q.read_file(r5), h6 = q.read_file(r6);
        KV_CHECK(c, wait_for(q, 6) == 6);
        const IoCompletion* c1 = by_user(q, 10);
        const IoCompletion* c2 = by_user(q, 11);
        const IoCompletion* c3 = by_user(q, 12);
        const IoCompletion* c4 = by_user(q, 13);
        const IoCompletion* c5 = by_user(q, 14);
        const IoCompletion* c6 = by_user(q, 15);
        KV_CHECK(c, c1 && c1->status == IoStatus::Done && c1->bytes.size == (64u << 10) && pattern_ok(c1, 0));
        KV_CHECK(c, c2 && c2->status == IoStatus::Done && c2->bytes.size == 12345 && pattern_ok(c2, 5000001));
        KV_CHECK(c, c3 && c3->status == IoStatus::Done && c3->bytes.size == 100 && pattern_ok(c3, kBig - 100));
        KV_CHECK(c, c4 && c4->status == IoStatus::Done && c4->bytes.size == 0);
        KV_CHECK(c, c5 && c5->status == IoStatus::Done && c5->bytes.size == 7 && pattern_ok(c5, kBig - 7));
        KV_CHECK(c, c6 && c6->status == IoStatus::Failed && c6->error == ENOENT);
        // The budget counted what the ranges read, not the file: 16 MB six times over would be 96.
        KV_CHECK(c, q.bytes_submitted - before == (64u << 10) + 12345 + 100 + 7);
        const IoCompletion* ranged[] = {c1, c2, c3, c4, c5};
        for (const IoCompletion* cc : ranged) if (cc && cc->bytes.data) mem_free(cc->bytes.data);
        q.reap(h1); q.reap(h2); q.reap(h3); q.reap(h4); q.reap(h5); q.reap(h6);

        // Stats: a file, a directory, nothing (Done, all false), and the long path. Nothing
        // is answered at submission.
        IoRequest s1; s1.path = big; s1.user = 20;
        IoRequest s2; s2.path = deep_dir; s2.user = 21;
        IoRequest s3; s3.path = missing; s3.user = 22;
        IoRequest s4; s4.path = deep; s4.user = 23; s4.priority = IoPriority::High;
        IoRequest s5; s5.path = big; s5.user = 24;
        // A mount point: another volume than the directory it is in (KR13).
#if defined(__linux__)
        const char* mount_point = "/proc";
#else
        const char* mount_point = nullptr;
#endif
        IoRequest s7; s7.path = mount_point; s7.user = 25;
        Handle g1 = q.stat_file(s1), g2 = q.stat_file(s2), g3 = q.stat_file(s3), g4 = q.stat_file(s4), g5 = q.stat_file(s5);
        Handle g7 = mount_point ? q.stat_file(s7) : Handle{};
        u32 stats = mount_point ? 6 : 5;
        KV_CHECK(c, !g1.is_null() && q.completions().len == 0 && q.pending() == stats);
        KV_CHECK(c, q.cancel(g5));
        KV_CHECK(c, wait_for(q, stats) == stats && q.pending() == 0);
        IoStat want;
        KV_CHECK(c, io_stat_file(big, &want) && want.is_file() && want.size == kBig);
        const IoCompletion* t1 = by_user(q, 20);
        const IoCompletion* t2 = by_user(q, 21);
        const IoCompletion* t3 = by_user(q, 22);
        const IoCompletion* t4 = by_user(q, 23);
        const IoCompletion* t5 = by_user(q, 24);
        KV_CHECK(c, t1 && t1->status == IoStatus::Done && t1->bytes.data == nullptr && t1->stat.is_file() && !t1->stat.is_dir() &&
                    t1->stat.size == kBig && t1->stat.mtime_ns == want.mtime_ns);
        KV_CHECK(c, t2 && t2->status == IoStatus::Done && t2->stat.is_dir() && !t2->stat.is_file());
        KV_CHECK(c, t3 && t3->status == IoStatus::Done && !t3->stat.is_file() && !t3->stat.is_dir() && t3->stat.size == 0);
        KV_CHECK(c, t4 && t4->status == IoStatus::Done && t4->stat.is_file() && t4->stat.size == plen);
        KV_CHECK(c, t5 && t5->status == IoStatus::Cancelled);
        // The volume: io_stat_file's, the same for a file and the directories above it, 0 for nothing.
        KV_CHECK(c, want.volume != 0 && t1 && t1->stat.volume == want.volume);
        KV_CHECK(c, t2 && t2->stat.volume == want.volume && t4 && t4->stat.volume == want.volume);
        KV_CHECK(c, t3 && t3->stat.volume == 0);
        if (mount_point) {
            IoStat mp, parent;
            KV_CHECK(c, io_stat_file(mount_point, &mp) && io_stat_file("/", &parent) && mp.volume != parent.volume);
            const IoCompletion* t7 = by_user(q, 25);
            KV_CHECK(c, t7 && t7->status == IoStatus::Done && t7->stat.is_dir() && t7->stat.volume == mp.volume);
            q.reap(g7);
        }
        KV_CHECK(c, q.stats_done == stats - 1 && q.stats_failed == 0);
        if (pass == 2) KV_CHECK(c, q.tasks_done == 0); // the stats are counted as stats
        q.reap(g1); q.reap(g2); q.reap(g3); q.reap(g4); q.reap(g5);

        // A stat still queued at free() is dropped with the queue.
        IoRequest s6; s6.path = deep; s6.user = 30;
        KV_CHECK(c, !q.stat_file(s6).is_null());
        q.free();
    }

    // Past what the OS takes (4,096 bytes on Linux): Failed with the OS's error.
    {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 4));
        char* huge = (char*)mem_alloc(5000);
        KV_TEST_HAVE(huge);
        memset(huge, 'y', 4999);
        huge[0] = '/';
        huge[4999] = 0;
        IoRequest r; r.path = huge; r.user = 40;
        Handle h = q.read_file(r);
        mem_free(huge); // copied
        KV_CHECK(c, !h.is_null() && wait_for(q, 1) == 1);
        const IoCompletion* cc = by_user(q, 40);
        KV_CHECK(c, cc && cc->status == IoStatus::Failed && cc->error != 0);
        q.reap(h);
        q.free();
    }

    io_remove_tree(dir.c_str());
}

// One convention for a blocking call that fails: its last parameter, an errno on every OS,
// set on failure and left alone on success.
void test_io_errors(kv::TestCtx& c) {
    using namespace kv;
    char path[400], sub[400], missing[400];
    LocalPath dir;
    i32 err = 0;
    KV_CHECK(c, io_make_temp_dir("kv-io-err", dir, &err) && err == 0);
    format(path, sizeof path, "%s/file.txt", dir.c_str());
    format(sub, sizeof sub, "%s/file.txt/under", dir.c_str());
    format(missing, sizeof missing, "%s/none/at/all", dir.c_str());
    KV_CHECK(c, io_write_file(path, "x", 1, &err) && err == 0);

    IoStat st;
    KV_CHECK(c, io_stat_file(path, &st, &err) && err == 0 && st.is_file());
    KV_CHECK(c, !io_stat_file(missing, &st, &err) && (err == ENOENT || err == ENOTDIR));
    err = 0;
    KV_CHECK(c, !io_rename(missing, path, &err) && err == ENOENT);
    err = 0;
    KV_CHECK(c, !io_remove(dir.c_str(), &err) && err != 0);              // not empty
    err = 0;
    KV_CHECK(c, !io_make_dirs(sub, &err) && err != 0);           // a file is in the way
    err = 0;
    KV_CHECK(c, io_list_files(missing, [](void*, const char*) { return true; }, nullptr, &err) == -1 && err != 0);
    err = 0;
    KV_CHECK(c, !io_list_dir(missing, 0, [](void*, const IoDirEntry&) { return true; }, nullptr, &err) && err != 0);
    err = 0;
    u64 at = 0, size = 0;
    KV_CHECK(c, !io_archive_entry(missing, "a", &at, &size, &err) && err == ENOENT);
    err = 0;
    KV_CHECK(c, !io_archive_entry(path, "a", &at, &size, &err) && err == EILSEQ); // one byte is no zip
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync));
    err = 0;
    KV_CHECK(c, !q.mount_dir(missing, &err) && err == ENOTDIR);
    err = 0;
    KV_CHECK(c, !q.mount_pack(missing, nullptr, &err) && err == ENOENT);
    q.free();
    LocalPath cwd;
    err = 0;
    KV_CHECK(c, io_current_dir(cwd, &err) && err == 0 && !cwd.empty());
    LocalPath tmp;
    KV_CHECK(c, io_temp_dir(tmp, &err) && err == 0 && io_is_dir(tmp.c_str()) && tmp.c_str()[tmp.len() - 1] != '/');
    KV_CHECK(c, strncmp(dir.c_str(), tmp.c_str(), tmp.len()) == 0); // io_make_temp_dir's are under it
    KV_CHECK(c, io_remove_tree(dir.c_str(), &err) && err == 0);
    KV_CHECK(c, io_remove_tree(dir.c_str(), &err) && err == 0);          // nothing there is gone already
}

// A read from the queue gives what io_read_file gives: an IoBytes, a NUL after the bytes,
// freed the same way; and one request's holder asks for its completion by the handle.
void test_io_take(kv::TestCtx& c) {
    using namespace kv;
    char path[400], empty[400];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("kv-io-take", dir));
    format(path, sizeof path, "%s/text.txt", dir.c_str());
    format(empty, sizeof empty, "%s/empty.txt", dir.c_str());
    KV_CHECK(c, io_write_file(path, "twelve bytes", 12) && io_write_file(empty, "", 0));

    IoBytes now;
    KV_CHECK(c, io_read_file(path, &now) && now.size == 12 && now.data[12] == 0);

    const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
    for (IoBackend backend : backends) {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 16, backend));
        IoRequest r; r.path = path;
        Handle h = q.read_file(r);
        r.path = empty;
        Handle he = q.read_file(r);
        r.path = path; r.offset = 7; r.length = 5;
        Handle hr = q.read_file(r);
        IoCompletion done;
        KV_CHECK(c, q.is_pending(h) && !q.take(h, &done)); // nothing completes inline
        for (u32 i = 0; i < 2000 && q.pending(); ++i) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, !q.is_pending(h));
        KV_CHECK(c, q.take(h, &done) && done.status == IoStatus::Done && done.request == h);
        KV_CHECK(c, done.bytes.size == now.size && done.bytes.alloc == mem_general() &&
                    memcmp(done.bytes.data, now.data, now.size + 1) == 0); // the NUL too
        KV_CHECK(c, strlen((const char*)done.bytes.data) == 12);
        done.bytes.free();
        KV_CHECK(c, done.bytes.data == nullptr && done.bytes.size == 0);
        KV_CHECK(c, !q.take(h, &done) && !q.is_pending(h)); // taken: the handle is no request's now
        KV_CHECK(c, q.take(he, &done) && done.status == IoStatus::Done && done.bytes.size == 0 &&
                    done.bytes.data && done.bytes.data[0] == 0); // an empty file is an empty string
        done.bytes.free();
        KV_CHECK(c, q.take(hr, &done) && done.bytes.size == 5 && strcmp((const char*)done.bytes.data, "bytes") == 0);
        done.bytes.free();
        // A write's completion has no bytes, and says how many it wrote; with no `out` it is dropped.
        char out[400];
        format(out, sizeof out, "%s/out.txt", dir.c_str());
        IoWriteRequest w; w.path = out; w.data = "abc"; w.size = 3;
        Handle hw = q.write_file(w);
        r = IoRequest{}; r.path = path;
        Handle hd = q.read_file(r);
        for (u32 i = 0; i < 2000 && q.pending(); ++i) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, q.take(hw, &done) && done.status == IoStatus::Done && done.written == 3 && !done.bytes.data);
        KV_CHECK(c, q.take(hd, nullptr) && q.completions().len == 0); // dropped: its bytes freed
        q.free();
    }
    now.free();
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// Whose a completion is: each owner's list holds its own and nobody else's, a request with
// no owner goes on the shared one, and a drain leaves nothing of the owner's behind, with
// the others' untouched. And an error is compared by name.
void test_io_owners(kv::TestCtx& c) {
    using namespace kv;
    char path[400], missing[400];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("kv-io-owners", dir));
    format(path, sizeof path, "%s/text.txt", dir.c_str());
    format(missing, sizeof missing, "%s/none.txt", dir.c_str());
    KV_CHECK(c, io_write_file(path, "twelve bytes", 12));

    const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
    for (IoBackend backend : backends) {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 32, backend));
        int a = 0, b = 0; // two owners: any address of one's own
        IoRequest r; r.path = path;
        r.owner = &a; r.user = 1; Handle ha1 = q.read_file(r);
        r.user = 2;               Handle ha2 = q.read_file(r);
        r.owner = &b; r.user = 3; Handle hb = q.read_file(r);
        r.path = missing; r.user = 4; Handle hbm = q.read_file(r);
        r.owner = nullptr; r.path = path; r.user = 5; Handle hn = q.read_file(r);
        KV_CHECK(c, q.pending(&a) == 2 && q.pending(&b) == 2 && q.pending() == 5 && q.completed_count() == 0);
        for (u32 i = 0; i < 2000 && q.pending(); ++i) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, q.completed_count() == 5 && q.pending(&a) == 0 && q.pending(&b) == 0);
        KV_CHECK(c, q.completions(&a).len == 2 && q.completions(&b).len == 2 && q.completions().len == 1);
        for (const IoCompletion& done : q.completions(&a)) KV_CHECK(c, done.owner == &a && (done.user == 1 || done.user == 2));
        for (const IoCompletion& done : q.completions(&b)) KV_CHECK(c, done.owner == &b && (done.user == 3 || done.user == 4));
        KV_CHECK(c, q.completions()[0].user == 5 && q.completions()[0].owner == nullptr);
        int nobody = 0;
        KV_CHECK(c, q.completions(&nobody).len == 0 && q.pending(&nobody) == 0);

        // By handle, whichever list it is on; and the error by its name.
        IoCompletion done;
        KV_CHECK(c, !q.is_pending(ha1) && q.take(ha1, &done) && done.status == IoStatus::Done && done.bytes.size == 12 && !done.not_found());
        done.bytes.free();
        KV_CHECK(c, q.completions(&a).len == 1 && !q.take(ha1, &done));
        KV_CHECK(c, q.take(hbm, &done) && done.not_found() && done.error == Err::NotFound);
        KV_CHECK(c, strcmp(os_error_name(done.error), "NotFound") == 0 && strcmp(os_error_name(0), "None") == 0);
        KV_CHECK(c, strcmp(os_error_name(Err::Refused), "Refused") == 0 && strcmp(os_error_name(-7), "Error") == 0);
        KV_CHECK(c, q.completed_count() == 3);

        // A drain: what `a` had finished is freed, what it has out is cancelled and waited
        // for, and nothing of its is left; b's and the shared list's stay.
        r.owner = &a; r.path = path; r.user = 6;
        Handle ha3 = q.read_file(r);
        KV_CHECK(c, !ha3.is_null() && q.pending(&a) == 1);
        q.drain(&a);
        KV_CHECK(c, q.pending(&a) == 0 && q.completions(&a).len == 0 && !q.is_pending(ha3) && !q.take(ha2, &done) && !q.take(ha3, &done));
        KV_CHECK(c, q.completed_count() == 2 && q.completions(&b).len == 1 && q.completions().len == 1 && q.pending() == 0);
        q.drain(&a); // again, with nothing: nothing
        // An owner can come back after a drain.
        Handle ha4 = q.read_file(r);
        for (u32 i = 0; i < 2000 && q.pending(); ++i) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, q.completions(&a).len == 1 && q.take(ha4, &done) && done.status == IoStatus::Done && done.user == 6);
        done.bytes.free();
        KV_CHECK(c, q.take(hb, nullptr) && q.take(hn, nullptr) && q.completed_count() == 0);
        q.free();
    }
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// A lock between processes by a file's name: taken once, refused with the holder's line
// while it is held (a second open of the file is another holder, to the OS), free again
// once let go. And the process's environment, set and taken away the same way on every OS.
void test_io_lock(kv::TestCtx& c) {
    using namespace kv;
    char path[400], holder[64];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("kv-io-lock", dir));
    format(path, sizeof path, "%s/state.lock", dir.c_str());
    Handle first, second;
    i32 err = 0;
    KV_CHECK(c, io_lock_file(path, "first", &first, holder, sizeof holder, &err) && os_handle_open(first) && err == 0 && holder[0] == 0);
    KV_CHECK(c, os_handle_kind(first) == OsKind::File);
    KV_CHECK(c, !io_lock_file(path, "second", &second, holder, sizeof holder, &err) && !os_handle_open(second) && err == EWOULDBLOCK);
    KV_CHECK(c, strncmp(holder, "first ", 6) == 0 && atoi(holder + 6) > 0); // who, and its process id
    io_unlock_file(first);
    err = 0;
    KV_CHECK(c, io_lock_file(path, "second", &second, holder, sizeof holder, &err) && err == 0);
    io_unlock_file(second);
    format(path, sizeof path, "%s/none/state.lock", dir.c_str());
    err = 0;
    KV_CHECK(c, !io_lock_file(path, "x", &first, nullptr, 0, &err) && err != 0 && err != EWOULDBLOCK); // cannot be made
    KV_CHECK(c, io_remove_tree(dir.c_str()));

    KV_CHECK(c, os_env_set("KV_TEST_IO_ENV", "set") && getenv("KV_TEST_IO_ENV") && strcmp(getenv("KV_TEST_IO_ENV"), "set") == 0);
    KV_CHECK(c, os_env_set("KV_TEST_IO_ENV", nullptr) && (!getenv("KV_TEST_IO_ENV") || !getenv("KV_TEST_IO_ENV")[0]));
    TimeDate d = time_local_date();
    KV_CHECK(c, d.year >= 2025 && d.month >= 1 && d.month <= 12 && d.day >= 1 && d.day <= 31 && d.hour >= 0 && d.hour < 24);
}

// What the OS opened is a Handle like any other: it says what it is, it can be described,
// and it goes stale when it is closed, in every copy.
void test_os_handles(kv::TestCtx& c) {
    using namespace kv;
    char path[400], text[400];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("kv-os-handle", dir));
    format(path, sizeof path, "%s/out.txt", dir.c_str());
    u32 open_before = os_handles_open();

    IoFileWriter w;
    KV_CHECK(c, w.open(path) && w.write("abc", 3) && w.print("%d", 12345));
    Handle h = w.file, copy = h;
    KV_CHECK(c, !h.is_null() && os_handle_open(h) && os_handle_kind(h) == OsKind::File);
    KV_CHECK(c, os_handles_open() == open_before + 1);
    KV_CHECK(c, strcmp(kind_name(h), "os.file") == 0); // an engine handle kind, as an entity's is
    OsHandleInfo info;
    KV_CHECK(c, os_handle_info(h, &info) && info.kind == OsKind::File);
    KV_CHECK(c, kv_handle_describe(h.bits, text, sizeof text) > 0 && strncmp(text, "os.file#", 8) == 0);
#if KV_DEV || KV_DEBUG
    // A dev build keeps what was opened and what has moved through it.
    KV_CHECK(c, strcmp(info.what, path) == 0 && info.bytes_out == 8 && info.bytes_in == 0 && info.opened_at > 0.0);
    KV_CHECK(c, strstr(text, path) && strstr(text, "8 written"));
#endif
    struct Seen { Handle want; u32 hits; } seen{h, 0};
    os_handles_each([](void* user, Handle each, const OsHandleInfo& i) { Seen& s = *(Seen*)user; if (each == s.want && i.kind == OsKind::File) ++s.hits; }, &seen);
    KV_CHECK(c, seen.hits == 1);

    // Closed: every copy is stale. It names nothing, describes as closed, and cannot be
    // written through, whatever the OS has since done with the value it held.
    KV_CHECK(c, w.close());
    KV_CHECK(c, !os_handle_open(copy) && os_handle_kind(copy) == OsKind::None && !os_handle_info(copy, &info));
    KV_CHECK(c, os_handles_open() == open_before);
    KV_CHECK(c, kv_handle_describe(copy.bits, text, sizeof text) > 0 && strstr(text, "closed"));
    IoFileWriter other; // a new file, which the OS may well give the old one's value
    char path2[400];
    format(path2, sizeof path2, "%s/other.txt", dir.c_str());
    KV_CHECK(c, other.open(path2) && other.file != copy);
    IoFileWriter stale;
    stale.file = copy;
    KV_CHECK(c, !stale.write("never", 5) && stale.error == EBADF); // not into other.txt
    stale.file = Handle{};
    KV_CHECK(c, other.close());
    IoBytes b;
    KV_CHECK(c, io_read_file(path2, &b) && b.size == 0); // untouched
    b.free();
    KV_CHECK(c, io_read_file(path, &b) && b.size == 8 && memcmp(b.data, "abc12345", 8) == 0);
    b.free();

    // An entity's handle, or any that is not the OS's, is simply not an OS handle.
    KV_CHECK(c, os_handle_kind(Handle::make(1, 1, 0)) == OsKind::None && !os_handle_open(Handle{}));
    KV_CHECK(c, io_remove_tree(dir.c_str()) && os_handles_open() == open_before);
}

// A blocking call from a system: nothing said in a loop that is not paced (a tool's, a
// test's); in one that is, a dev or debug build warns once for the system and the call.
namespace {
void blocker_blocks(kv::TickContext&) { kv::io_is_file("."); kv::io_is_dir("."); }
constinit const kv::SystemDesc k_blocker_systems[] = {{.name = ".blocks", .phase = kv::Phase::Sim, .fn = blocker_blocks}};
const kv::ModuleDesc k_blocker = {.name = "blocker", .systems = k_blocker_systems};
} // namespace

void test_io_blocking_in_ticks(kv::TestCtx& c) {
    using namespace kv;
    c.begin("blocking calls in a tick");
    const ModuleDesc* const list[] = {&platform_module, &k_blocker};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    u32 before = io_blocking_warnings();
    u32 ticks = 0;
    for (u32 i = 0; i < 10; ++i) ticks += engine_frame(e, 1.0 / 60.0);
    KV_CHECK(c, ticks > 0 && io_blocking_warnings() == before); // not paced: a system may block
    io_warn_blocking_in_ticks(true);
    for (u32 i = 0; i < 10; ++i) engine_frame(e, 1.0 / 60.0);
    KV_CHECK(c, io_blocking_warnings() == before + (KV_DEV ? 2u : 0u)); // io_is_file and io_is_dir, once each
    KV_CHECK(c, io_is_dir(".") && io_blocking_warnings() == before + (KV_DEV ? 2u : 0u)); // outside any system: fine
    io_warn_blocking_in_ticks(false);
    engine_shutdown(e);
}
