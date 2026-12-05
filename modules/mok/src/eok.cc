// The effect format (korvid/mok/eok.h).
#include "korvid/mok/eok.h"
#include <string.h>

namespace kv {

bool eok_read(const u8* data, usize size, EokView* out, const char** why) {
    auto fail = [&](const char* w) { if (why) *why = w; return false; };
    if (!data || size < sizeof(EokHeader)) return fail("too short for an .eok");
    const EokHeader* h = (const EokHeader*)data;
    if (h->magic != kEokMagic) return fail("not an .eok");
    if (h->version == 0 || h->version > kEokVersion) return fail("an .eok version this build does not read");
    if (h->file_size != size) return fail("its size is not the header's");
    if (h->emitters > 4096) return fail("too many emitters");
    usize need = sizeof(EokHeader) + (usize)h->emitters * sizeof(EokEmitter) + h->strings;
    if (need != size) return fail("its records and strings are not its size");
    const char* strings = (const char*)(data + sizeof(EokHeader) + (usize)h->emitters * sizeof(EokEmitter));
    if (h->strings && strings[h->strings - 1] != 0) return fail("its strings are not ended");
    auto ok_str = [&](u32 o) { return o == kEokNone || o < h->strings; };
    if (!ok_str(h->name)) return fail("its name is past its strings");
    const EokEmitter* em = (const EokEmitter*)(data + sizeof(EokHeader));
    for (u32 i = 0; i < h->emitters; ++i) {
        if (!ok_str(em[i].name) || !ok_str(em[i].texture)) return fail("an emitter's string is past its strings");
        if (em[i].size_over_life.count > 8 || em[i].color_over_life.count > 8 || em[i].length_over_life.count > 8 || em[i].ring_shape.count > 8) return fail("a curve of more than eight keys");
        if (em[i].bursts > 4) return fail("more than four bursts");
    }
    out->header = h;
    out->emitters = em;
    out->strings = strings;
    out->strings_size = h->strings;
    return true;
}

u32 EokBuilder::str(const char* s) {
    if (!s) return kEokNone;
    usize n = strlen(s);
    for (u32 at = 0; at < strings.len;) { // each string once
        usize m = strlen(strings.data + at);
        if (m == n && !memcmp(strings.data + at, s, n)) return at;
        at += (u32)m + 1;
    }
    u32 at = strings.len;
    char* dst = strings.push_n((u32)n + 1);
    memcpy(dst, s, n + 1);
    return at;
}

void eok_write(EokBuilder& b, const char* name, Array<u8>& out) {
    u32 name_at = b.str(name ? name : "");
    EokHeader h{};
    h.magic = kEokMagic;
    h.version = kEokVersion;
    h.emitters = b.emitters.len;
    h.strings = b.strings.len;
    h.file_size = sizeof(EokHeader) + (u64)b.emitters.len * sizeof(EokEmitter) + b.strings.len;
    h.name = name_at;
    out.clear();
    u8* dst = out.push_n((u32)h.file_size);
    memcpy(dst, &h, sizeof h);
    if (b.emitters.len) memcpy(dst + sizeof h, b.emitters.data, (usize)b.emitters.len * sizeof(EokEmitter));
    if (b.strings.len) memcpy(dst + sizeof h + (usize)b.emitters.len * sizeof(EokEmitter), b.strings.data, b.strings.len);
}

} // namespace kv
