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
#include <errno.h>
#include <string.h>

namespace {

using namespace kv;

void put16(Array<u8>& b, u32 v) { b.push((u8)v); b.push((u8)(v >> 8)); }
void put32(Array<u8>& b, u32 v) { put16(b, v & 0xffff); put16(b, v >> 16); }

struct ZipEntry {
    const char* name;
    u16         method;  // 0 stored, 8 deflate
    Array<u8>   data;    // as stored
    u32         size;    // what it claims, inflated
    u32         crc;
    u32         offset = 0;
};

// A zip of the entries as they claim to be: local headers, the data, the central directory.
void zip_of(Array<ZipEntry>& entries, Array<u8>& out) {
    out.clear();
    for (ZipEntry& e : entries) {
        e.offset = out.len;
        put32(out, 0x04034b50); put16(out, 20); put16(out, 0x0800); put16(out, e.method);
        put32(out, 0); put32(out, e.crc); put32(out, e.data.len); put32(out, e.size);
        put16(out, (u32)strlen(e.name)); put16(out, 0);
        for (const char* p = e.name; *p; ++p) out.push((u8)*p);
        for (u8 v : e.data) out.push(v);
    }
    u32 cd = out.len;
    for (ZipEntry& e : entries) {
        put32(out, 0x02014b50); put16(out, 20); put16(out, 20); put16(out, 0x0800); put16(out, e.method);
        put32(out, 0); put32(out, e.crc); put32(out, e.data.len); put32(out, e.size);
        put16(out, (u32)strlen(e.name)); put16(out, 0); put16(out, 0); put16(out, 0); put16(out, 0);
        put32(out, 0); put32(out, e.offset);
        for (const char* p = e.name; *p; ++p) out.push((u8)*p);
    }
    u32 cd_size = out.len - cd;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0); put16(out, entries.len); put16(out, entries.len);
    put32(out, cd_size); put32(out, cd); put16(out, 0);
}

// Raw deflate of `n` bytes of `src`: zlib's framing taken off.
void deflated(const u8* src, usize n, Array<u8>& out) {
    usize cap = deflate_bound(n);
    Array<u8> z{};
    z.resize_fill((u32)cap, 0);
    void* state = mem_alloc(KV_DEFLATE_STATE_BYTES);
    usize got = deflate_zlib(src, n, z.data, cap, state);
    mem_free(state);
    out.clear();
    for (usize i = 2; i + 4 < got; ++i) out.push(z.data[i]);
    z.free();
}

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
        ZipEntry e{name, method, {}, size, crc_of};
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
    for (ZipEntry& e : es) e.data.free();
    es.free();
    zip.free();
    KV_CHECK(c, io_remove_tree(dir.c_str()));
}
