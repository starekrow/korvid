// A mounted zip's sizes are its own word (engine slice 16, Z1): an entry that claims more than
// its mount's caps is refused before anything is allocated for it, on both backends and by
// the blocking reads; a stored entry whose two sizes differ is malformed; a bad CRC fails in
// every build. The archive is made here, byte by byte, so each entry can lie as it likes.
#include "korvid/core/path.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/array.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/inflate/inflate.h"
#include "zip_builder.h"
#include <errno.h>
#include <string.h>

namespace {

using namespace kv;
using namespace kv::zipb;

IoStatus read_one(IoQueue& q, const char* path, Array<u8>& out, i32* err) {
    IoRequest r;
    r.path = path;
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
            *err = done.error;
            return done.status;
        }
        time_sleep(0.0005);
    }
    return IoStatus::Pending;
}

} // namespace

void test_io_mount_caps(kv::TestCtx& c) {
    using namespace kv;
    c.begin("io mount caps, a zip's lies");
    u8 text[100];
    for (u32 i = 0; i < sizeof text; ++i) text[i] = (u8)('a' + i % 7);
    u32 crc = crc32(0, text, sizeof text);
    Array<ZipEntry> es{};
    auto add = [&](const char* name, u16 method, u32 size, u32 crc_of) {
        ZipEntry e{};
        e.name = name; e.method = method; e.size = size; e.crc = crc_of;
        es.push(e);
        return &es[es.len - 1];
    };
    deflated(text, sizeof text, add("ok.txt", 8, sizeof text, crc)->data);
    deflated(text, sizeof text, add("lie.bin", 8, 64u << 20, crc)->data);   // 64 MiB from a few bytes: past the ratio
    ZipEntry* big = add("big.bin", 8, 300u << 20, 0);                         // 300 MiB from 1 MiB: past the entry cap
    big->data.resize_fill(1u << 20, 0);
    ZipEntry* two = add("two.bin", 0, 8u << 20, 0);                           // stored, but 4 bytes for 8 MiB
    for (u32 i = 0; i < 4; ++i) two->data.push((u8)'x');
    deflated(text, sizeof text, add("crc.txt", 8, sizeof text, crc ^ 1)->data); // a CRC that is wrong
    Array<u8> zip{};
    zip_of(es, zip);

    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-caps", dir));
    char path[400];
    format(path, sizeof path, "%s/hostile.zip", dir.c_str());
    KV_CHECK(c, io_write_file(path, zip.data, zip.len));

    const IoBackend backends[] = {IoBackend::Sync, IoBackend::Auto};
    for (IoBackend backend : backends) {
        IoQueue q;
        KV_CHECK(c, q.init(nullptr, 64, backend));
        i32 err = 0;
        Array<u8> got{};
        KV_CHECK(c, q.mount(path, "skins/hostile", IoQueue::IoMountHeld, &err));
        KV_CHECK(c, read_one(q, "skins/hostile/ok.txt", got, &err) == IoStatus::Done && got.len == sizeof text &&
                        memcmp(got.data, text, sizeof text) == 0);
        KV_CHECK(c, read_one(q, "skins/hostile/lie.bin", got, &err) == IoStatus::Failed && err == EFBIG);
        KV_CHECK(c, read_one(q, "skins/hostile/lie.bin", got, &err) == IoStatus::Failed && err == EFBIG); // again: logged once
        KV_CHECK(c, read_one(q, "skins/hostile/big.bin", got, &err) == IoStatus::Failed && err == EFBIG);
        KV_CHECK(c, read_one(q, "skins/hostile/two.bin", got, &err) == IoStatus::Failed && err == EILSEQ);
        KV_CHECK(c, read_one(q, "skins/hostile/crc.txt", got, &err) == IoStatus::Failed && err == EILSEQ); // in every build
        // The blocking reads, as the CLI makes them.
        IoBytes b{};
        KV_CHECK(c, q.read_now("skins/hostile/ok.txt", &b, nullptr, &err) && b.size == sizeof text);
        b.free();
        KV_CHECK(c, !q.read_now("skins/hostile/lie.bin", &b, nullptr, &err) && err == EFBIG);
        KV_CHECK(c, !q.read_now("skins/hostile/big.bin", &b, nullptr, &err) && err == EFBIG);
        KV_CHECK(c, !q.read_now("skins/hostile/two.bin", &b, nullptr, &err) && err == EILSEQ);
        KV_CHECK(c, !q.read_now("skins/hostile/crc.txt", &b, nullptr, &err) && err == EILSEQ);
        // Listed with what they claim: a cap refuses the read, not the name.
        u64 size = 0;
        KV_CHECK(c, q.locate("skins/hostile/big.bin", &size, &err) >= 0 && size == (300ull << 20));
        got.free();
        q.free();
    }
    free_entries(es);
    zip.free();
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}
