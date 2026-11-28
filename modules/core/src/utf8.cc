#include "korvid/core/utf8.h"
#include "korvid/core/hash.h"
#include "korvid/core/path.h"
#include <string.h>

namespace kv {

namespace {
#include "casefold.inl"

// The next character of [p, end) folded, as bytes into out (1 to 4); the bytes taken in *took.
// A byte that is not UTF-8 is itself.
u32 fold_next(const char* p, const char* end, char out[KV_UTF8_MAX_BYTES], u32* took) {
    u8 b = (u8)*p;
    if (b < 0x80) { out[0] = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b); *took = 1; return 1; }
    u32 step = 0;
    u32 cp = utf8_decode(p, (usize)(end - p), &step);
    *took = step;
    if (cp == KV_UTF8_REPLACEMENT && !(step == 3 && (u8)p[0] == 0xEF && (u8)p[1] == 0xBF && (u8)p[2] == 0xBD)) {
        out[0] = (char)b; // malformed: the byte as it is
        return 1;
    }
    return utf8_encode(utf8_fold_cp(cp), out);
}

} // namespace

u32 utf8_fold_cp(u32 cp) {
    if (cp < 0x80) return cp >= 'A' && cp <= 'Z' ? cp + 32 : cp;
    u32 lo = 0, hi = k_casefold_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (k_casefold[mid][0] < cp) lo = mid + 1; else hi = mid;
    }
    return lo < k_casefold_count && k_casefold[lo][0] == cp ? k_casefold[lo][1] : cp;
}

void utf8_fold(const char* text, usize len, PathBuf& out) {
    out.clear();
    if (!text) return;
    out.reserve(len);
    const char* end = text + len;
    for (const char* p = text; p < end;) {
        char b[KV_UTF8_MAX_BYTES];
        u32 took = 0, n = fold_next(p, end, b, &took);
        out.append(b, n);
        p += took;
    }
}

bool utf8_fold_equal(const char* a, const char* b) {
    if (!a || !b) return a == b;
    const char* ea = a + strlen(a);
    const char* eb = b + strlen(b);
    while (a < ea && b < eb) {
        char fa[KV_UTF8_MAX_BYTES], fb[KV_UTF8_MAX_BYTES];
        u32 ta = 0, tb = 0;
        u32 na = fold_next(a, ea, fa, &ta), nb = fold_next(b, eb, fb, &tb);
        if (na != nb || memcmp(fa, fb, na) != 0) return false;
        a += ta; b += tb;
    }
    return a == ea && b == eb;
}

u64 utf8_fold_hash(const char* s) {
    // The folded bytes, a block at a time, through the same hash as hash_str of the folded
    // string: hash_bytes over a small buffer would differ, so the folded form is made whole.
    LocalPath folded;
    utf8_fold(s, s ? strlen(s) : 0, folded);
    return hash_str(folded.c_str());
}

const char* utf8_fold_version() { return k_casefold_version; }

u32 utf8_decode(const char* s, usize len, u32* advance) {
    if (len == 0) { *advance = 0; return 0; }
    const u8* p = (const u8*)s;
    u8 b0 = p[0];
    *advance = 1;
    if (b0 < 0x80) return b0;
    u32 need, cp, min;
    if      (b0 >= 0xC2 && b0 <= 0xDF) { need = 1; cp = b0 & 0x1F; min = 0x80; }
    else if (b0 >= 0xE0 && b0 <= 0xEF) { need = 2; cp = b0 & 0x0F; min = 0x800; }
    else if (b0 >= 0xF0 && b0 <= 0xF4) { need = 3; cp = b0 & 0x07; min = 0x10000; }
    else return KV_UTF8_REPLACEMENT; // a continuation byte, C0/C1 (always overlong), or F5..FF
    if (len < 1 + need) return KV_UTF8_REPLACEMENT;
    for (u32 i = 1; i <= need; ++i) {
        u8 b = p[i];
        if ((b & 0xC0) != 0x80) return KV_UTF8_REPLACEMENT; // also stops at a NUL
        cp = (cp << 6) | (b & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return KV_UTF8_REPLACEMENT;
    *advance = 1 + need;
    return cp;
}

u32 utf8_next(const char*& p) {
    if (!*p) return 0;
    // At most four bytes are looked at, and a NUL stops the continuation check before
    // anything past it is read, so the length bound can be generous.
    u32 adv;
    u32 cp = utf8_decode(p, KV_UTF8_MAX_BYTES, &adv);
    p += adv;
    return cp;
}

u32 utf8_encode(u32 cp, char out[KV_UTF8_MAX_BYTES]) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = KV_UTF8_REPLACEMENT;
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

bool utf8_valid(const char* s, usize len) {
    usize at = 0;
    while (at < len) {
        u32 adv;
        u32 cp = utf8_decode(s + at, len - at, &adv);
        // U+FFFD itself is three bytes; a one-byte replacement is a malformed byte.
        if (cp == KV_UTF8_REPLACEMENT && adv == 1) return false;
        at += adv;
    }
    return true;
}

usize utf8_count(const char* s) {
    usize n = 0;
    while (utf8_next(s)) ++n;
    return n;
}

usize utf8_prefix(const char* s, usize len) {
    if (len == 0) return 0;
    // Walk back over at most three continuation bytes to the sequence's lead.
    usize lead = len;
    u32 back = 0;
    while (lead > 0 && back < 3 && ((u8)s[lead - 1] & 0xC0) == 0x80) { --lead; ++back; }
    if (lead == 0) return len;              // only continuation bytes: malformed, kept
    u8 b0 = (u8)s[lead - 1];
    u32 need = b0 >= 0xC2 && b0 <= 0xDF ? 1 : b0 >= 0xE0 && b0 <= 0xEF ? 2 : b0 >= 0xF0 && b0 <= 0xF4 ? 3 : 0;
    if (need == 0) return len;              // ASCII or a malformed lead: nothing is cut
    if (back < need) return lead - 1;       // the last sequence is cut: drop it
    return len;
}

usize utf8_copy(char* dst, usize cap, const char* src) {
    if (cap == 0) return 0;
    usize n = src ? strlen(src) : 0;
    if (n > cap - 1) n = utf8_prefix(src, cap - 1);
    if (n) memcpy(dst, src, n);
    memset(dst + n, 0, cap - n);
    return n;
}

void utf8_trim(char* s) {
    usize n = strlen(s);
    s[utf8_prefix(s, n)] = 0;
}

} // namespace kv
