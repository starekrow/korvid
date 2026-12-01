// Mounts on both backends: a pack written by kpak_write (indexed, aligned), a plain zip
// from Python (deflated entries, offsets from the local headers), a loose directory over
// both; lookups by logical path, the last mount first; misses, bad paths and unsupported
// entries; a corrupted pack byte caught by the CRC check.
#include "korvid/core/path.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/arena.h"
#include "korvid/core/array.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/pack/zip.h"
#include "foreign_zip.h"
#include <limits.h> // PATH_MAX
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace kv;

bool to_file(void* user, const void* p, usize n) { return ((IoFileWriter*)user)->write(p, n); }

// Reads one logical path to completion: the status, and the bytes when Done.
IoStatus read_one(IoQueue& q, const char* path, Array<u8>& out, i32* err) {
    IoRequest r;
    r.path = path;
    r.user = 77;
    Handle h = q.read_asset(r);
    out.clear();
    if (h.is_null()) return IoStatus::Failed;
    for (u32 i = 0; i < 2000; ++i) {
        q.pump();
        for (const IoCompletion& c : q.completions()) {
            if (c.request != h) continue;
            IoCompletion done = c;
            q.reap(h);
            for (usize k = 0; k < done.bytes.size; ++k) out.push(((const u8*)done.bytes.data)[k]);
            done.bytes.free();
            if (err) *err = done.error;
            return done.status;
        }
        time_sleep(0.0005);
    }
    return IoStatus::Pending;
}

void with_backend(TestCtx& c, IoBackend backend, const char* dir, const char* pack, const char* zip, const char* bad) {
    IoQueue q;
    KV_CHECK(c, q.init(nullptr, 64, backend));
    Array<u8> got;
    i32 err = 0;
    KV_CHECK(c, read_one(q, "x/a.txt", got, &err) == IoStatus::Failed && err == ENOENT); // nothing mounted

    KV_CHECK(c, q.mount_pack(zip) && q.mount_pack(pack));
    KV_CHECK(c, read_one(q, "x/a.txt", got, &err) == IoStatus::Done && got.len == 9 && memcmp(got.data, "from pack", 9) == 0);
    KV_CHECK(c, read_one(q, "x//./big.bin", got, &err) == IoStatus::Done && got.len == 20000 && got[19999] == (u8)((19999u * 3u) & 0xFFu));
    KV_CHECK(c, read_one(q, "x/empty", got, &err) == IoStatus::Done && got.len == 0);
    // From the plain zip, under the pack: a deflated map, the second of a duplicated name.
    KV_CHECK(c, read_one(q, "maps/town.tmj", got, &err) == IoStatus::Done && got.len == 600 && memcmp(got.data, "{\"width\": 4}", 12) == 0);
    KV_CHECK(c, read_one(q, "dup.txt", got, &err) == IoStatus::Done && got.len == 6 && memcmp(got.data, "second", 6) == 0);
    KV_CHECK(c, read_one(q, "tiles/grass.png", got, &err) == IoStatus::Done && got.len == 9);
    KV_CHECK(c, q.inflated >= 1 && q.header_reads >= 2);
    // Misses and refusals.
    KV_CHECK(c, read_one(q, "x/none", got, &err) == IoStatus::Failed && err == ENOENT);
    KV_CHECK(c, read_one(q, "../x/a.txt", got, &err) == IoStatus::Failed && err == ENOENT);    // /x/a.txt: in the tree, under no mount
    KV_CHECK(c, read_one(q, "../../x/a.txt", got, &err) == IoStatus::Failed && err == EINVAL); // above the root
    KV_CHECK(c, read_one(q, "/assets/x//./a.txt", got, &err) == IoStatus::Done && got.len == 9); // absolute, one path
    // A loose directory mounted last wins over both packs.
    KV_CHECK(c, q.mount_dir(dir));
    KV_CHECK(c, read_one(q, "x/a.txt", got, &err) == IoStatus::Done && got.len == 10 && memcmp(got.data, "from loose", 10) == 0);
    KV_CHECK(c, read_one(q, "x/big.bin", got, &err) == IoStatus::Done && got.len == 20000); // not loose: falls through to the pack
    KV_CHECK(c, !q.mount_dir("/nonexistent/korvid") && !q.mount_pack("/nonexistent.kpak"));
    q.free();

    // A pack with one byte of an entry's data flipped: the CRC check catches it, in every build.
    IoQueue b;
    KV_CHECK(c, b.init(nullptr, 8, backend) && b.mount_pack(bad));
    IoStatus st = read_one(b, "x/big.bin", got, &err);
    KV_CHECK(c, st == IoStatus::Failed && err == EILSEQ && b.crc_failures == 1);
    KV_CHECK(c, read_one(b, "x/a.txt", got, &err) == IoStatus::Done); // the rest still reads
    b.free();
    got.free();
}

} // namespace

void test_io_mounts(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io mounts");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-mount", dir));
    char loose[320], pack[320], zip[320], bad[320], path[352];
    format(loose, sizeof loose, "%s/loose", dir.c_str());
    format(pack, sizeof pack, "%s/game.kpak", dir.c_str());
    format(zip, sizeof zip, "%s/plain.zip", dir.c_str());
    format(bad, sizeof bad, "%s/bad.kpak", dir.c_str());
    io_make_dirs(loose);
    format(path, sizeof path, "%s/x", loose);
    io_make_dirs(path);
    format(path, sizeof path, "%s/x/a.txt", loose);
    KV_CHECK(c, io_write_file(path, "from loose", 10));

    static u8 big[20000];
    for (u32 i = 0; i < sizeof big; ++i) big[i] = (u8)(i * 3);
    const PackWriteFile files[] = {{"x/a.txt", "from pack", 9}, {"x/big.bin", big, sizeof big}, {"x/empty", "", 0}};
    const char* why = nullptr;
    IoFileWriter w;
    KV_CHECK(c, w.open(pack));
    MemScope scope;
    KV_CHECK(c, kpak_write(files, to_file, &w, mem_scratch(), &why));
    KV_CHECK(c, w.close());
    KV_CHECK(c, io_write_file(zip, k_foreign, sizeof k_foreign));
    // The bad pack: the same, with a byte in big.bin's data flipped (the first entry after
    // the index is x/a.txt; big.bin's data starts on a later 4 KiB boundary).
    IoBytes packed;
    KV_CHECK(c, io_read_file(pack, &packed));
    u8* bytes = packed.data;
    usize n = packed.size;
    usize target = 0;
    for (usize at = 0; at + 4 < n; at += KV_PACK_ALIGN)
        if (at && bytes[at] == 0 && bytes[at + 1] == 3 && bytes[at + 2] == 6) { target = at + 100; break; }
    KV_CHECK(c, target != 0);
    bytes[target] ^= 0xFF;
    KV_CHECK(c, io_write_file(bad, bytes, n));
    packed.free();

    with_backend(c, IoBackend::Sync, loose, pack, zip, bad);
    with_backend(c, IoBackend::Auto, loose, pack, zip, bad);

    // An archive that holds this program's files under a prefix, a pack among them, as an
    // Android package does: the pack mounted where it lies inside the outer file, and the
    // outer one's entries under the prefix, named without it.
    {
        char outer[320];
        format(outer, sizeof outer, "%s/outer.zip", dir.c_str());
        IoBytes inner;
        KV_CHECK(c, io_read_file(pack, &inner));
        const PackWriteFile outer_files[] = {{"assets/game.kpak", inner.data, inner.size}, {"assets/x/a.txt", "from outer", 10}, {"other/secret", "no", 2}};
        IoFileWriter ow;
        KV_CHECK(c, ow.open(outer));
        KV_CHECK(c, kpak_write(outer_files, to_file, &ow, mem_scratch(), &why));
        KV_CHECK(c, ow.close());
        u64 at = 0, size = 0;
        KV_CHECK(c, io_archive_entry(outer, "assets/game.kpak", &at, &size) && size == inner.size && at > 0);
        KV_CHECK(c, !io_archive_entry(outer, "assets/none", &at, &size) && !io_archive_entry(zip, "maps/town.tmj", &at, &size)); // missing; deflated
        KV_CHECK(c, io_archive_entry(outer, "assets/game.kpak", &at, &size));
        const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
        for (IoBackend backend : backends) {
            IoQueue q;
            Array<u8> got;
            i32 err = 0;
            KV_CHECK(c, q.init(nullptr, 16, backend));
            KV_CHECK(c, q.mount_pack(outer, "assets/"));
            KV_CHECK(c, read_one(q, "x/a.txt", got, &err) == IoStatus::Done && got.len == 10 && memcmp(got.data, "from outer", 10) == 0);
            KV_CHECK(c, read_one(q, "other/secret", got, &err) == IoStatus::Failed && err == ENOENT); // outside the prefix
            KV_CHECK(c, read_one(q, "assets/x/a.txt", got, &err) == IoStatus::Failed && err == ENOENT); // named without it
            KV_CHECK(c, read_one(q, "game.kpak", got, &err) == IoStatus::Done && got.len == inner.size);
            KV_CHECK(c, q.mount_pack_at(outer, at, size));
            KV_CHECK(c, read_one(q, "x/a.txt", got, &err) == IoStatus::Done && got.len == 9 && memcmp(got.data, "from pack", 9) == 0);
            KV_CHECK(c, read_one(q, "x/big.bin", got, &err) == IoStatus::Done && got.len == 20000 && got[19999] == (u8)((19999u * 3u) & 0xFFu));
            KV_CHECK(c, !q.mount_pack_at(outer, at, size + (1u << 30)) && !q.mount_pack_at(outer, at + 1, size - 1)); // past the end; not an archive
            q.free();
            // A prefix on a plain zip, its entry deflated.
            IoQueue z;
            KV_CHECK(c, z.init(nullptr, 16, backend) && z.mount_pack(zip, "maps/"));
            KV_CHECK(c, read_one(z, "town.tmj", got, &err) == IoStatus::Done && got.len == 600);
            KV_CHECK(c, read_one(z, "dup.txt", got, &err) == IoStatus::Failed && err == ENOENT);
            z.free();
        }
        inner.free();
        io_remove(outer);
    }

    io_remove(path); format(path, sizeof path, "%s/x", loose); io_remove(path); io_remove(loose);
    io_remove(pack); io_remove(zip); io_remove(bad); io_remove(dir.c_str());
}

// The tree's mounts (engine slice 15, P5): a directory at a place under /assets, served only
// under it, named without it, by a relative or an absolute path, held inside it (a link out
// refused, EACCES; a ".." that leaves it is not under it, and above the root is EINVAL),
// and taken away; a place under /user; a pack at a place; places outside the two refused.
void test_io_mount_at(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io mount at a prefix");
    char skin[320], outside[320], path[400];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-mountat", dir));
    format(skin, sizeof skin, "%s/skin", dir.c_str());
    format(outside, sizeof outside, "%s/secret.txt", dir.c_str());
    format(path, sizeof path, "%s/img", skin);
    KV_CHECK(c, io_make_dirs(path));
    format(path, sizeof path, "%s/main.kim", skin);
    KV_CHECK(c, io_write_file(path, "screen", 6));
    format(path, sizeof path, "%s/img/a.png", skin);
    KV_CHECK(c, io_write_file(path, "png", 3));
    KV_CHECK(c, io_write_file(outside, "secret", 6));
#if !defined(_WIN32)
    format(path, sizeof path, "%s/out.txt", skin);
    KV_CHECK(c, symlink(outside, path) == 0);              // a link out of it
    format(path, sizeof path, "%s/same.png", skin);
    KV_CHECK(c, symlink("img/a.png", path) == 0);          // a link that stays in it
#endif
    const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
    for (IoBackend backend : backends) {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 64, backend));
        i32 err = 0;
        Array<u8> got{};
        KV_CHECK(c, q.mount(skin, "skins/blue", IoQueue::IoMountHeld, &err));
        KV_CHECK(c, read_one(q, "skins/blue/main.kim", got, &err) == IoStatus::Done && got.len == 6);
        KV_CHECK(c, read_one(q, "skins/blue/img/a.png", got, &err) == IoStatus::Done && got.len == 3);
        KV_CHECK(c, read_one(q, "main.kim", got, &err) == IoStatus::Failed && err == ENOENT);             // not under the prefix
        KV_CHECK(c, read_one(q, "/assets/skins/blue/main.kim", got, &err) == IoStatus::Done && got.len == 6);  // absolute
        KV_CHECK(c, read_one(q, "skins/blue/img/../main.kim", got, &err) == IoStatus::Done && got.len == 6);   // ".." inside it
        KV_CHECK(c, read_one(q, "skins/blue/../secret.txt", got, &err) == IoStatus::Failed && err == ENOENT);  // out of it: not its
        KV_CHECK(c, read_one(q, "../../secret.txt", got, &err) == IoStatus::Failed && err == EINVAL);          // above the root
#if !defined(_WIN32)
        KV_CHECK(c, read_one(q, "skins/blue/out.txt", got, &err) == IoStatus::Failed && err == EACCES);   // refused, by name
        KV_CHECK(c, read_one(q, "skins/blue/same.png", got, &err) == IoStatus::Done && got.len == 3);
#endif
        KV_CHECK(c, !q.unmount("skins/red") && q.unmount("skins/blue"));
        KV_CHECK(c, read_one(q, "skins/blue/main.kim", got, &err) == IoStatus::Failed && err == ENOENT);
        KV_CHECK(c, !q.unmount("skins/blue"));
        KV_CHECK(c, !q.mount(skin, "", IoQueue::IoMountHeld, &err) && !q.mount(skin, nullptr, IoQueue::IoMountHeld, &err));
        KV_CHECK(c, !q.mount(skin, "/elsewhere", 0, &err) && err == EINVAL && !q.mount(skin, "../../x", 0, &err) && !q.mount(skin, "/assetsX", 0, &err));
        // Under /user: the place a program gives its own files.
        KV_CHECK(c, q.mount(skin, "/user/data", 0, &err) && read_one(q, "/user/data/img/a.png", got, &err) == IoStatus::Done && got.len == 3);
        KV_CHECK(c, read_one(q, "img/a.png", got, &err) == IoStatus::Failed && err == ENOENT && q.unmount("/user/data")); // not /assets's
        got.free();
        q.free();
    }
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}


// Paths of any length (engine slice 15, P2): a directory mounted at a prefix of 4,986 bytes
// serves a logical path of 5,000; a pack holds an entry whose name is 5,000 bytes, read back;
// io_list_files walks a tree deeper than any buffer it once had.
void test_io_mount_long(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io mounts, long paths");
    LocalPath dir, prefix, logical, name, path;
    KV_CHECK(c, io_make_temp_dir("korvid-mountlong", dir));
    for (u32 i = 0; prefix.len() < 4980; ++i) prefix.appendf("seg%05u/", i); // 9 bytes a segment
    logical.set(prefix.c_str(), prefix.len());
    while (logical.len() < 5000 - 4) logical.append('f');
    logical.append(".txt");
    path.setf("%s/%s", dir.c_str(), logical.c_str() + prefix.len());
    KV_CHECK(c, logical.len() == 5000 && io_write_file(path.c_str(), "far", 3));
    // A pack with one entry of 5,000 bytes' name.
    for (u32 i = 0; name.len() < 5000 - 10; ++i) name.appendf("d%07u/", i);
    while (name.len() < 4996) name.append('n');
    name.append(".bin");
    PackWriteFile files[] = {{name.c_str(), "deep", 4}};
    LocalPath pack;
    pack.setf("%s/long.kpak", dir.c_str());
    IoFileWriter w;
    const char* why = nullptr;
    {
        MemScope scope; // kpak_write's temporaries, on the scratch
        KV_CHECK(c, name.len() == 5000 && w.open(pack.c_str()) && kpak_write(Span<const PackWriteFile>{files, 1}, to_file, &w, mem_scratch(), &why) && w.close());
    }
    const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
    for (IoBackend backend : backends) {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 64, backend));
        i32 err = 0;
        Array<u8> got{};
        KV_CHECK(c, q.mount(dir.c_str(), prefix.c_str(), IoQueue::IoMountHeld, &err) && q.mount_pack(pack.c_str()));
        KV_CHECK(c, read_one(q, logical.c_str(), got, &err) == IoStatus::Done && got.len == 3 && !memcmp(got.data, "far", 3));
        KV_CHECK(c, read_one(q, name.c_str(), got, &err) == IoStatus::Done && got.len == 4 && !memcmp(got.data, "deep", 4));
        KV_CHECK(c, q.unmount(prefix.c_str()));
        got.free();
        q.free();
    }
    // A tree of 100-byte directories as deep as the OS's path limit lets it go (38: 3,838
    // bytes below the root on Linux; macOS's PATH_MAX is 1,024), listed whole. Past the
    // limit is the OS's error, said as the OS's (engine slice 15).
    u32 levels = 38;
#if defined(PATH_MAX)
    while (levels > 1 && dir.len() + levels * 101 + sizeof "/leaf.txt" >= PATH_MAX) --levels;
#endif
    LocalPath deep;
    deep.set(dir.c_str());
    for (u32 i = 0; i < levels; ++i) { deep.append('/'); for (u32 k = 0; k < 100; ++k) deep.append((char)('a' + i % 26)); }
    KV_CHECK(c, io_make_dirs(deep.c_str()));
    deep.append("/leaf.txt");
    KV_CHECK(c, io_write_file(deep.c_str(), "x", 1));
    struct Seen { u32 n = 0; usize longest = 0; } seen;
    KV_CHECK(c, io_list_files(dir.c_str(), [](void* u, const char* rel) { Seen& s = *(Seen*)u; ++s.n; usize l = strlen(rel); if (l > s.longest) s.longest = l; return true; }, &seen) >= 3);
    KV_CHECK(c, seen.longest == deep.len() - dir.len() - 1);
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}

// A path whatever its case (engine slice 15, P6): a directory's file and a pack's entry read
// by a path of another case, the exact one first; a file made after a directory was listed
// for a miss is found too (the listing is made again when the directory changes); a pack
// with two names that differ only in case is refused when it is written, naming both.
void test_io_mount_case(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io mounts, case");
    LocalPath dir, sub, file, pack;
    KV_CHECK(c, io_make_temp_dir("korvid-mountcase", dir));
    sub.setf("%s/loose/Rocks", dir.c_str());
    KV_CHECK(c, io_make_dirs(sub.c_str()));
    file.setf("%s/Rock.png", sub.c_str());
    KV_CHECK(c, io_write_file(file.c_str(), "rock", 4));
    PackWriteFile files[] = {{"Ships/Big.png", "big", 3}};
    pack.setf("%s/case.kpak", dir.c_str());
    {
        MemScope scope;
        IoFileWriter w;
        const char* why = nullptr;
        KV_CHECK(c, w.open(pack.c_str()) && kpak_write(Span<const PackWriteFile>{files, 1}, to_file, &w, mem_scratch(), &why) && w.close());
        PackWriteFile twins[] = {{"a/Hud.json", "1", 1}, {"a/hud.JSON", "2", 1}};
        IoFileWriter w2;
        LocalPath bad;
        bad.setf("%s/twins.kpak", dir.c_str());
        KV_CHECK(c, w2.open(bad.c_str()) && !kpak_write(Span<const PackWriteFile>{twins, 2}, to_file, &w2, mem_scratch(), &why) && why &&
                    strstr(why, "a/Hud.json") && strstr(why, "a/hud.JSON") && strstr(why, "only in case"));
        w2.close();
    }
    LocalPath loose;
    loose.setf("%s/loose", dir.c_str());
    const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
    for (IoBackend backend : backends) {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 64, backend));
        i32 err = 0;
        Array<u8> got{};
        KV_CHECK(c, q.mount_pack(pack.c_str()) && q.mount_dir(loose.c_str()));
        KV_CHECK(c, read_one(q, "Rocks/Rock.png", got, &err) == IoStatus::Done && got.len == 4);     // exact
        KV_CHECK(c, read_one(q, "rocks/ROCK.PNG", got, &err) == IoStatus::Done && got.len == 4);     // the directory's, by another case
        KV_CHECK(c, read_one(q, "/ASSETS/rocks/rock.png", got, &err) == IoStatus::Failed && err == ENOENT); // the tree's own names keep their case
        KV_CHECK(c, read_one(q, "ships/big.PNG", got, &err) == IoStatus::Done && got.len == 3);      // the pack's, by another case
        KV_CHECK(c, read_one(q, "rocks/none.png", got, &err) == IoStatus::Failed && err == ENOENT);
        // Made after the directory was listed for the miss above.
        LocalPath later;
        later.setf("%s/Late.png", sub.c_str());
        KV_CHECK(c, io_write_file(later.c_str(), "late", 4));
        KV_CHECK(c, read_one(q, "ROCKS/late.png", got, &err) == IoStatus::Done && got.len == 4);
        io_remove(later.c_str());
        got.free();
        q.free();
    }
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}
