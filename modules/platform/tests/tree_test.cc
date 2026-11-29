// The process's tree (engine slice 16, KR58): one skin as a directory and as a zip, mounted,
// read through the regular file functions and the queue the same way; names as old zips write
// them; writes refused; hostile archives refused at their cap or check; an unmount while a
// read borrows the pack's file; a thread reading while the main one mounts and unmounts.
#include "korvid/core/path.h"
#include "korvid/platform/io.h"
#include "korvid/core/array.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/atomic.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "zip_builder.h"
#include <errno.h>
#include <string.h>

namespace {

using namespace kv;
using namespace kv::zipb;

// What a listing gave: "name kind size" lines, joined.
struct Seen { Array<char> text; };
bool seen_one(void* user, const IoDirEntry& e) {
    char line[200];
    i32 n = format(line, sizeof line, "%s %c %llu;", e.name, e.st.kind == IoKind::Dir ? 'd' : 'f',
                   (unsigned long long)(e.st.kind == IoKind::File ? e.st.size : 0));
    memcpy(((Seen*)user)->text.push_n((u32)n), line, (usize)n);
    return true;
}
bool walked_one(void* user, const char* rel, const IoStat& st) {
    char line[300];
    i32 n = format(line, sizeof line, "%s %llu;", rel, (unsigned long long)st.size);
    memcpy(((Seen*)user)->text.push_n((u32)n), line, (usize)n);
    return true;
}
bool same(Seen& a, Seen& b) {
    a.text.push(0); b.text.push(0);
    bool ok = !strcmp(a.text.data, b.text.data);
    if (!ok) KV_ERROR("test", "'%s' and '%s' differ", a.text.data, b.text.data);
    a.text.free(); b.text.free();
    return ok;
}
Seen listed(const char* dir) {
    Seen s{};
    if (!io_list_dir(dir, IoListSizes, seen_one, &s)) { const char* x = "(failed)"; memcpy(s.text.push_n(8), x, 8); }
    return s;
}
Seen walked(const char* dir) {
    Seen s{};
    io_list_files_stat(dir, walked_one, &s);
    return s;
}

IoCompletion wait_for(IoQueue& q, Handle h) {
    for (u32 i = 0; i < 4000; ++i) {
        q.pump();
        IoCompletion c;
        if (q.take(h, &c)) return c;
        time_sleep(0.0005);
    }
    return IoCompletion{};
}

struct Reader {
    const char* path;
    u32 runs = 0, read = 0, missing = 0, wrong = 0;
    u32 stop = 0;
};
void reader_main(void* arg) {
    Reader& r = *(Reader*)arg;
    while (!atomic_load(&r.stop, MO_ACQUIRE)) {
        IoBytes b;
        i32 err = 0;
        ++r.runs;
        if (io_read_file(r.path, &b, nullptr, &err)) { if (b.size == 11 && !memcmp(b.data, "hello there", 11)) ++r.read; else ++r.wrong; b.free(); }
        else if (err == ENOENT) ++r.missing;
        else ++r.wrong;
    }
}

} // namespace

void test_io_tree(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io tree, a skin as a directory and a zip");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-tree", dir));
    char path[600];
    // The skin unzipped: Main.bmp, region.txt, sub/x.txt.
    static const char bmp[] = "BM pretend bitmap bytes, long enough to deflate deflate deflate deflate";
    format(path, sizeof path, "%s/skin/sub", dir.c_str());
    KV_CHECK(c, io_make_dirs(path));
    format(path, sizeof path, "%s/skin/Main.bmp", dir.c_str());
    KV_CHECK(c, io_write_file(path, bmp, sizeof bmp - 1));
    format(path, sizeof path, "%s/skin/region.txt", dir.c_str());
    KV_CHECK(c, io_write_file(path, "[Normal]", 8));
    format(path, sizeof path, "%s/skin/sub/x.txt", dir.c_str());
    KV_CHECK(c, io_write_file(path, "hello there", 11));
    // The same zipped, no directory entries (sub/ only in a name), Main.bmp deflated; then a
    // CP437 name, a timestamped entry, an encrypted one, and the three names that climb out.
    Array<ZipEntry> es{};
    es.push(file_entry("Main.bmp", bmp, sizeof bmp - 1, true));
    es.push(file_entry("region.txt", "[Normal]", 8, false));
    es.push(file_entry("sub/x.txt", "hello there", 11, false));
    Array<u8> zip{};
    zip_of(es, zip);
    char zpath[600];
    format(zpath, sizeof zpath, "%s/skin.wsz", dir.c_str());
    KV_CHECK(c, io_write_file(zpath, zip.data, zip.len));
    {
        ZipEntry cp = file_entry("caf\x82.txt", "x", 1, false); // CP437's é, no UTF-8 flag
        cp.gp = 0;
        es.push(cp);
        ZipEntry t = file_entry("timed.txt", "t", 1, false);
        put16(t.extra, 0x5455); put16(t.extra, 5); t.extra.push(1); put32(t.extra, 1700000000u);
        es.push(t);
        ZipEntry enc = file_entry("locked.txt", "secret", 6, false);
        enc.gp |= 1;
        es.push(enc);
        es.push(file_entry("../out.txt", "no", 2, false));
        es.push(file_entry("/etc/out.txt", "no", 2, false));
        es.push(file_entry("C:\\out.txt", "no", 2, false));
    }
    Array<u8> zip2{};
    zip_of(es, zip2);
    char z2path[600];
    format(z2path, sizeof z2path, "%s/odd.zip", dir.c_str());
    KV_CHECK(c, io_write_file(z2path, zip2.data, zip2.len));

    char skin[600];
    format(skin, sizeof skin, "%s/skin", dir.c_str());
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 64, IoBackend::Auto));
    // Before a tree is attached, /user is the OS's: nothing there.
    KV_CHECK(c, !io_is_dir("/user/skins/dir") && !io_tree_attached(q));
    io_tree_attach(q);
    KV_CHECK(c, io_tree_attached(q));
    i32 err = 0;
    KV_CHECK(c, q.mount(skin, "/user/skins/dir", IoQueue::IoMountHeld, &err));
    KV_CHECK(c, q.mount(zpath, "/user/skins/zip", IoQueue::IoMountHeld, &err));
    KV_CHECK(c, q.mount(z2path, "/user/odd", IoQueue::IoMountHeld, &err));

    // The same listing, stats, walk and bytes through the same calls.
    { Seen a = listed("/user/skins/dir"), b = listed("/user/skins/zip"); KV_CHECK(c, same(a, b)); }
    { Seen a = listed("/user/skins/dir/sub"), b = listed("/user/skins/zip/sub"); KV_CHECK(c, same(a, b)); }
    { Seen a = walked("/user/skins/dir"), b = walked("/user/skins/zip"); KV_CHECK(c, same(a, b)); }
    { Seen a = listed("/user/skins"); a.text.push(0); KV_CHECK(c, !strcmp(a.text.data, "dir d 0;zip d 0;")); a.text.free(); }
    IoBytes x, y;
    KV_CHECK(c, io_read_file("/user/skins/dir/Main.bmp", &x) && io_read_file("/user/skins/zip/Main.bmp", &y) && x.size == y.size &&
                    !memcmp(x.data, y.data, x.size) && y.data[y.size] == 0);
    x.free(); y.free();
    IoStat s1, s2;
    KV_CHECK(c, io_stat_file("/user/skins/zip/sub/x.txt", &s2) && s2.kind == IoKind::File && s2.size == 11 && s2.mtime_ns != 0);
    KV_CHECK(c, io_stat_file("/user/skins/dir/sub/x.txt", &s1) && s1.size == s2.size);
    KV_CHECK(c, io_stat_file("/user/skins/zip/sub", &s2) && s2.kind == IoKind::Dir && io_is_dir("/user/skins/zip/sub"));
    KV_CHECK(c, io_is_file("/user/skins/zip/region.txt") && !io_is_file("/user/skins/zip/sub"));
    KV_CHECK(c, !io_stat_file("/user/skins/zip/nope.txt", &s2, &err) && err == ENOENT);
    KV_CHECK(c, !io_read_file("/user/skins/zip/sub", &x, nullptr, &err) && err == EISDIR);
    KV_CHECK(c, !io_list_dir("/user/skins/zip/region.txt", 0, seen_one, nullptr, &err) && err == ENOTDIR);
    // Whatever its case, listed as written; through a `..` that stays inside.
    KV_CHECK(c, io_read_file("/user/skins/zip/MAIN.BMP", &x) && x.size == sizeof bmp - 1);
    x.free();
    KV_CHECK(c, io_read_file("/user/skins/zip/sub/../region.txt", &x) && x.size == 8);
    x.free();
    // Names as old zips write them: CP437 read as such; the extended timestamp's time.
    { Seen a = listed("/user/odd"); a.text.push(0);
      KV_CHECK(c, strstr(a.text.data, "caf\xc3\xa9.txt f 1;") && strstr(a.text.data, "locked.txt f 6;") && !strstr(a.text.data, "out.txt"));
      a.text.free(); }
    KV_CHECK(c, io_stat_file("/user/odd/timed.txt", &s2) && s2.mtime_ns == 1700000000ll * 1000000000ll);
    KV_CHECK(c, io_read_file("/user/odd/CAF\xc3\x89.TXT", &x) && x.size == 1); // É folds to é
    x.free();
    // Hostile names: not listed, not read; an encrypted entry listed, not read.
    KV_CHECK(c, !io_read_file("/user/odd/out.txt", &x, nullptr, &err) && err == ENOENT);
    KV_CHECK(c, !io_read_file("/user/out.txt", &x, nullptr, &err) && err == ENOENT);
    KV_CHECK(c, !io_read_file("/user/odd/locked.txt", &x, nullptr, &err) && err == ENOTSUP);

    // Read-only: every way of writing under the tree.
    KV_CHECK(c, !io_write_file("/user/skins/zip/new.txt", "x", 1, &err) && err == EROFS);
    KV_CHECK(c, !io_write_file("/user/skins/dir/new.txt", "x", 1, &err) && err == EROFS);
    KV_CHECK(c, !io_make_dirs("/user/skins/zip/d", &err) && err == EROFS);
    KV_CHECK(c, !io_remove("/user/skins/dir/region.txt", &err) && err == EROFS);
    KV_CHECK(c, !io_remove_tree("/user/skins/dir", &err) && err == EROFS);
    KV_CHECK(c, !io_rename("/user/skins/dir/region.txt", "/tmp/x", &err) && err == EROFS);
    IoFileWriter w;
    KV_CHECK(c, !w.open("/assets/anything.txt") && w.error == EROFS);
    w.close();
    format(path, sizeof path, "%s/skin/region.txt", dir.c_str());
    KV_CHECK(c, io_is_file(path)); // the directory itself is untouched
    {
        IoWriteRequest wr;
        wr.path = "/user/skins/zip/q.txt"; wr.data = "x"; wr.size = 1;
        IoCompletion done = wait_for(q, q.write_file(wr));
        KV_CHECK(c, done.status == IoStatus::Failed && done.error == EROFS);
    }

    // The queue's read_file and stat_file: whole, a range of a stored entry, of a deflated one
    // (inflated, checked, cut), of a directory's file.
    {
        IoRequest r;
        r.path = "/user/skins/zip/sub/x.txt";
        IoCompletion done = wait_for(q, q.read_file(r));
        KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == 11);
        done.bytes.free();
        r.offset = 6; r.length = 3;
        done = wait_for(q, q.read_file(r));
        KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == 3 && !memcmp(done.bytes.data, "the", 3));
        done.bytes.free();
        r.path = "/user/skins/zip/Main.bmp"; r.offset = 3; r.length = 7;
        done = wait_for(q, q.read_file(r));
        KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == 7 && !memcmp(done.bytes.data, "pretend", 7));
        done.bytes.free();
        r.offset = 60; r.length = 0; // to its end
        done = wait_for(q, q.read_file(r));
        KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == sizeof bmp - 1 - 60);
        done.bytes.free();
        r.path = "/user/skins/dir/sub/x.txt"; r.offset = 6; r.length = 5;
        done = wait_for(q, q.read_file(r));
        KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == 5 && !memcmp(done.bytes.data, "there", 5));
        done.bytes.free();
        IoRequest st;
        st.path = "/user/skins/zip/Main.bmp";
        done = wait_for(q, q.stat_file(st));
        KV_CHECK(c, done.status == IoStatus::Done && done.stat.kind == IoKind::File && done.stat.size == sizeof bmp - 1);
        st.path = "/user/skins/zip/sub";
        done = wait_for(q, q.stat_file(st));
        KV_CHECK(c, done.status == IoStatus::Done && done.stat.kind == IoKind::Dir);
    }

    // Unmounted while a read borrows the pack's file: the read completes as it was.
    {
        IoRequest r;
        r.path = "/user/skins/zip/region.txt";
        Handle h = q.read_asset(r);
        KV_CHECK(c, q.unmount("/user/skins/zip"));
        IoCompletion done = wait_for(q, h);
        KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == 8 && !memcmp(done.bytes.data, "[Normal]", 8));
        done.bytes.free();
        KV_CHECK(c, !io_read_file("/user/skins/zip/region.txt", &x, nullptr, &err) && err == ENOENT);
        KV_CHECK(c, q.mount(zpath, "/user/skins/zip", IoQueue::IoMountHeld, &err));
    }

    // A thread reads through the tree while this one mounts and unmounts under it: each read
    // finds the file or finds nothing, never a half-made mount (run under --sanitize thread).
    {
        Reader rd;
        rd.path = "/user/race/sub/x.txt";
        OsThread t;
        KV_CHECK(c, os_thread_start(&t, reader_main, &rd));
        for (u32 i = 0; i < 300; ++i) {
            KV_CHECK(c, q.mount(i & 1 ? skin : zpath, "/user/race", 0, &err));
            time_sleep(0.0001);
            KV_CHECK(c, q.unmount("/user/race"));
        }
        atomic_store(&rd.stop, 1u, MO_RELEASE);
        os_thread_join(&t);
        KV_INFO("test", "tree race: %u reads, %u found, %u missing, %u wrong", rd.runs, rd.read, rd.missing, rd.wrong);
        KV_CHECK(c, rd.wrong == 0 && rd.read + rd.missing == rd.runs);
    }

    // Detached: /user is the OS's again.
    io_tree_detach(q);
    KV_CHECK(c, !io_tree_attached(q) && !io_read_file("/user/skins/zip/region.txt", &x, nullptr, &err) && err != EROFS);
    q.free();
    free_entries(es);
    zip.free();
    zip2.free();
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// Hostile archives refused at the cap or check that names them (KR58's corpus, made here).
void test_io_tree_hostile(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io tree, hostile archives");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-hostile", dir));
    char path[600];
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 64, IoBackend::Sync));
    io_tree_attach(q);
    i32 err = 0;
    // Past the cap of entries: 1,001 against a cap of 1,000 (the default is 65,535, which only a
    // Zip64 archive's count can pass).
    {
        static char names[1001][12];
        Array<ZipEntry> few{};
        for (u32 i = 0; i < 1001; ++i) { format(names[i], sizeof names[i], "f%05u", i); few.push(file_entry(names[i], "", 0, false)); }
        Array<u8> z{};
        zip_of(few, z);
        format(path, sizeof path, "%s/few.zip", dir.c_str());
        KV_CHECK(c, io_write_file(path, z.data, z.len));
        IoMountCaps caps;
        caps.entries = 1000;
        KV_CHECK(c, !q.mount(path, "/user/few", 0, caps, &err) && err == EFBIG);
        caps.entries = 1001;
        KV_CHECK(c, q.mount(path, "/user/few", 0, caps, &err) && q.unmount("/user/few"));
        free_entries(few); z.free();
    }
    // A bomb by its total: entries each under the entry cap, together past the total.
    {
        Array<ZipEntry> es{};
        for (u32 i = 0; i < 5; ++i) {
            ZipEntry e = file_entry(i == 0 ? "a" : i == 1 ? "b" : i == 2 ? "c" : i == 3 ? "d" : "e", "x", 1, true);
            e.size = 250u << 20; // 250 MiB each from a few bytes: past the ratio too, but the total is checked first, at mount
            es.push(e);
        }
        Array<u8> z{};
        zip_of(es, z);
        format(path, sizeof path, "%s/total.zip", dir.c_str());
        KV_CHECK(c, io_write_file(path, z.data, z.len));
        KV_CHECK(c, !q.mount(path, "/user/total", 0, &err) && err == EFBIG);
        free_entries(es); z.free();
    }
    // A truncated central directory: not a usable zip.
    {
        Array<ZipEntry> es{};
        es.push(file_entry("a.txt", "abc", 3, false));
        Array<u8> z{};
        zip_of(es, z);
        u32 eocd = z.len - 22;
        z.data[eocd + 12] = 200; // the directory said to be 200 bytes, running into the end record
        format(path, sizeof path, "%s/cut.zip", dir.c_str());
        KV_CHECK(c, io_write_file(path, z.data, z.len));
        KV_CHECK(c, !q.mount(path, "/user/cut", 0, &err) && err == EILSEQ);
        free_entries(es); z.free();
    }
    // A bad CRC, read through the regular function: EILSEQ.
    {
        Array<ZipEntry> es{};
        ZipEntry e = file_entry("a.txt", "abc", 3, false);
        e.crc ^= 1;
        es.push(e);
        Array<u8> z{};
        zip_of(es, z);
        format(path, sizeof path, "%s/crc.zip", dir.c_str());
        KV_CHECK(c, io_write_file(path, z.data, z.len));
        KV_CHECK(c, q.mount(path, "/user/crc", 0, &err));
        IoBytes b;
        KV_CHECK(c, !io_read_file("/user/crc/a.txt", &b, nullptr, &err) && err == EILSEQ);
        free_entries(es); z.free();
    }
    q.free();
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

namespace {

struct Names { u32 sub = 0, files = 0; };
void count_names(void* user, const char* name, u64) {
    Names& n = *(Names*)user;
    if (!strcmp(name, "sub/")) ++n.sub; else ++n.files;
}

bool read_each_walked(void* user, const char* rel, const IoStat&) {
    LocalPath p;
    p.setf("%s/%s", (const char*)user, rel);
    IoBytes b;
    i32 err = 0;
    if (io_read_file(p.c_str(), &b, nullptr, &err)) b.free();
    return true;
}

} // namespace

// A watched archive (IoMountWatch): replaced, read again, a read made before completing as it
// was; made unusable, unmounted. And list_now names a directory once, not once an entry.
void test_io_tree_watch(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io tree, a watched archive");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-watch", dir));
    char path[600], next[600];
    format(path, sizeof path, "%s/skin.wsz", dir.c_str());
    format(next, sizeof next, "%s/next.wsz", dir.c_str());
    auto write_zip = [&](const char* to, const char* text, usize n) {
        Array<ZipEntry> es{};
        es.push(file_entry("region.txt", text, n, false));
        es.push(file_entry("sub/a.txt", "a", 1, false));
        es.push(file_entry("sub/b.txt", "b", 1, false));
        Array<u8> z{};
        zip_of(es, z);
        bool ok = io_write_file(to, z.data, z.len);
        free_entries(es);
        z.free();
        return ok;
    };
    KV_CHECK(c, write_zip(path, "[Normal]", 8));
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 64, IoBackend::Sync));
    io_tree_attach(q);
    i32 err = 0;
    KV_CHECK(c, q.mount(path, "/user/w", IoQueue::IoMountHeld | IoQueue::IoMountWatch, &err));
    Names n;
    q.list_now(q.mount_count() - 1, "/user/w", count_names, &n);
    KV_CHECK(c, n.sub == 1 && n.files == 1);
    IoBytes b;
    KV_CHECK(c, io_read_file("/user/w/region.txt", &b) && b.size == 8);
    b.free();
    // Replaced, under a read already queued.
    IoRequest r;
    r.path = "/user/w/region.txt";
    Handle early = q.read_asset(r);
    KV_CHECK(c, write_zip(next, "[Changed!!]", 11) && io_rename(next, path));
    bool changed = false;
    for (u32 i = 0; i < 200 && !changed; ++i) {
        q.pump();
        for (const IoMountChange& ch : q.mount_changes()) if (!strcmp(ch.at.c_str(), "/user/w") && !ch.gone) changed = true;
        if (!changed) time_sleep(0.01);
    }
    KV_CHECK(c, changed);
    IoCompletion done = wait_for(q, early);
    KV_CHECK(c, done.status == IoStatus::Done && done.bytes.size == 8); // read from the archive it was made against
    done.bytes.free();
    KV_CHECK(c, io_read_file("/user/w/region.txt", &b) && b.size == 11 && !memcmp(b.data, "[Changed!!]", 11));
    b.free();
    // No longer a zip: unmounted, said.
    KV_CHECK(c, io_write_file(path, "not a zip at all", 16));
    bool gone = false;
    for (u32 i = 0; i < 200 && !gone; ++i) {
        q.pump();
        for (const IoMountChange& ch : q.mount_changes()) if (ch.gone) gone = true;
        if (!gone) time_sleep(0.01);
    }
    KV_CHECK(c, gone && !io_read_file("/user/w/region.txt", &b, nullptr, &err) && err == ENOENT);
    q.free();
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// A mount and its reads from mutated archive bytes: a heavy test (KV_FUZZ_SECONDS;
// docs/design/heavy-tests.md). Each archive mounts or is refused with a reason, and every
// entry it lists is read or refused, never out of bounds (run under --sanitize address,undefined).
void test_io_tree_fuzz(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io tree, fuzzed");
    TestFuzz f("zip mount");
    if (!f.on) return;
    static const char bmp[] = "BM pretend bitmap bytes, long enough to deflate deflate deflate deflate";
    Array<ZipEntry> es{};
    es.push(file_entry("Main.bmp", bmp, sizeof bmp - 1, true));
    es.push(file_entry("region.txt", "[Normal]", 8, false));
    es.push(file_entry("sub/x.txt", "hello there", 11, true));
    Array<u8> seed{}, buf{};
    zip_of(es, seed);
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-zipfuzz", dir));
    LocalPath path;
    path.setf("%s/f.zip", dir.c_str());
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 64, IoBackend::Sync));
    io_tree_attach(q);
    u32 mounted = 0, refused = 0;
    while (f.more()) {
        buf.clear();
        for (u8 v : seed) buf.push(v);
        for (u32 e = 0, edits = 1 + f.below(6); e < edits; ++e) {
            u32 at = f.below(buf.len);
            switch (f.below(4)) {
            case 0: buf[at] = (u8)f.next(); break;
            case 1: buf[at] ^= (u8)(1u << f.below(8)); break;
            case 2: { static const u8 v[] = {0, 0xff, 0x7f, 0x80, 1}; buf[at] = v[f.below(5)]; break; }
            default: if (at > 22) buf.len = at; break;
            }
        }
        if (!io_write_file(path.c_str(), buf.data, buf.len)) continue;
        i32 err = 0;
        if (!q.mount(path.c_str(), "/user/fz", 0, &err)) { ++refused; KV_CHECK(c, err != 0); continue; }
        ++mounted;
        io_list_files_stat("/user/fz", read_each_walked, (void*)"/user/fz");
        KV_CHECK(c, q.unmount("/user/fz"));
    }
    KV_INFO("test", "zip mount fuzz: %u archives, %u mounted, %u refused", mounted + refused, mounted, refused);
    KV_CHECK(c, mounted > 0 && refused > 0);
    q.free();
    free_entries(es);
    seed.free();
    buf.free();
    io_remove_tree(dir.c_str());
}
