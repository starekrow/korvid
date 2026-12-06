// A zip made byte by byte, so each entry can say what it likes: its name's bytes, flags,
// method, claimed sizes, DOS time and extra fields. For the mount tests (engine slice 16).
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include "korvid/inflate/inflate.h"
#include <string.h>

namespace kv {
namespace zipb {

inline void put16(Array<u8>& b, u32 v) { b.push((u8)v); b.push((u8)(v >> 8)); }
inline void put32(Array<u8>& b, u32 v) { put16(b, v & 0xffff); put16(b, v >> 16); }

struct ZipEntry {
    const char* name;            // its bytes as written (CP437, a "../", whatever)
    u16         method = 0;      // 0 stored, 8 deflate
    Array<u8>   data;            // as stored
    u32         size = 0;        // what it claims, inflated
    u32         crc = 0;
    u16         gp = 0x0800;     // general purpose flags: the UTF-8 flag by default; bit 0 encrypted
    u16         dtime = 0, ddate = (u16)((40 << 9) | (1 << 5) | 1); // 2020-01-01 00:00
    Array<u8>   extra;           // the central directory's extra fields
    u32         offset = 0;
};

// A zip of the entries as they claim to be: local headers, the data, the central directory.
inline void zip_of(Array<ZipEntry>& entries, Array<u8>& out) {
    out.clear();
    for (ZipEntry& e : entries) {
        e.offset = out.len;
        put32(out, 0x04034b50); put16(out, 20); put16(out, e.gp); put16(out, e.method);
        put16(out, e.dtime); put16(out, e.ddate); put32(out, e.crc); put32(out, e.data.len); put32(out, e.size);
        put16(out, (u32)strlen(e.name)); put16(out, 0);
        for (const char* p = e.name; *p; ++p) out.push((u8)*p);
        for (u8 v : e.data) out.push(v);
    }
    u32 cd = out.len;
    for (ZipEntry& e : entries) {
        put32(out, 0x02014b50); put16(out, 20); put16(out, 20); put16(out, e.gp); put16(out, e.method);
        put16(out, e.dtime); put16(out, e.ddate); put32(out, e.crc); put32(out, e.data.len); put32(out, e.size);
        put16(out, (u32)strlen(e.name)); put16(out, e.extra.len); put16(out, 0); put16(out, 0); put16(out, 0);
        put32(out, 0); put32(out, e.offset);
        for (const char* p = e.name; *p; ++p) out.push((u8)*p);
        for (u8 v : e.extra) out.push(v);
    }
    u32 cd_size = out.len - cd;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0); put16(out, entries.len); put16(out, entries.len);
    put32(out, cd_size); put32(out, cd); put16(out, 0);
}

// Raw deflate of `n` bytes of `src`: zlib's framing taken off.
inline void deflated(const u8* src, usize n, Array<u8>& out) {
    usize cap = deflate_bound(n);
    Array<u8> z{};
    z.resize_fill(cap, 0);
    void* state = mem_alloc(KV_DEFLATE_STATE_BYTES);
    KV_TEST_HAVE(state);
    usize got = deflate_zlib(src, n, z.data, cap, state);
    mem_free(state);
    out.clear();
    for (usize i = 2; i + 4 < got; ++i) out.push(z.data[i]);
    z.free();
}

// An entry holding `text`, stored or deflated, its sizes and CRC true.
inline ZipEntry file_entry(const char* name, const void* text, usize n, bool deflate) {
    ZipEntry e{};
    e.name = name;
    e.size = (u32)n;
    e.crc = crc32(0, text, n);
    if (deflate) { e.method = 8; deflated((const u8*)text, n, e.data); }
    else { e.method = 0; e.data.clear(); for (usize i = 0; i < n; ++i) e.data.push(((const u8*)text)[i]); }
    return e;
}

inline void free_entries(Array<ZipEntry>& es) { for (ZipEntry& e : es) { e.data.free(); e.extra.free(); } es.free(); }

} // namespace zipb
} // namespace kv
