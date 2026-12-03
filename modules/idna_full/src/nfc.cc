// Korvid idna_full: NFC (nfc.h). Decompose, put combining marks in their order, compose:
// Unicode's algorithm (UAX 15) as written, over tables made by data/idna.lua. A name is
// normalized once a connection, so nothing here is tuned: no quick check, no fast path.
#include "nfc.h"

namespace kv {

namespace {

#include "nfc_tables.inl"

// Hangul syllables are arithmetic (the Unicode Standard, 3.12): no table holds them.
constexpr u32 kSBase = 0xAC00, kLBase = 0x1100, kVBase = 0x1161, kTBase = 0x11A7;
constexpr u32 kLCount = 19, kVCount = 21, kTCount = 28, kNCount = kVCount * kTCount, kSCount = kLCount * kNCount;

template <class T, usize N> constexpr u32 count_of(const T (&)[N]) { return (u32)N; }

u32 combining_class(u32 cp) {
    if (cp < 0x300) return 0;
    u32 lo = 0, hi = count_of(k_nfc_ccc);
    while (hi - lo > 1) {
        u32 mid = (lo + hi) / 2;
        if ((k_nfc_ccc[mid] >> 8) <= cp) lo = mid; else hi = mid;
    }
    return k_nfc_ccc[lo] & 0xFF;
}

// What `a` followed by `b` composes to, or 0.
u32 compose(u32 a, u32 b) {
    if (a - kLBase < kLCount && b - kVBase < kVCount) return kSBase + ((a - kLBase) * kVCount + (b - kVBase)) * kTCount;
    if (a - kSBase < kSCount && (a - kSBase) % kTCount == 0 && b - kTBase - 1 < kTCount - 1) return a + (b - kTBase);
    u64 key = ((u64)a << 21) | b;
    u32 lo = 0, hi = count_of(k_nfc_compose);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        u64 at = k_nfc_compose[mid] >> 21;
        if (at == key) return (u32)(k_nfc_compose[mid] & 0x1FFFFF);
        if (at < key) lo = mid + 1; else hi = mid;
    }
    return 0;
}

} // namespace

u32 nfc_decompose(u32 cp, u32* to) {
    if (cp - kSBase < kSCount) {
        u32 s = cp - kSBase, t = s % kTCount;
        to[0] = kLBase + s / kNCount;
        to[1] = kVBase + (s % kNCount) / kTCount;
        if (t) to[2] = kTBase + t;
        return t ? 3 : 2;
    }
    if (cp < 0xC0) return 0;
    u32 lo = 0, hi = count_of(k_nfc_decomp);
    while (lo < hi) {
        u32 mid = (lo + hi) / 2, at = k_nfc_decomp[mid] & 0x1FFFFF;
        if (at < cp) { lo = mid + 1; continue; }
        if (at > cp) { hi = mid; continue; }
        const u16* p = k_nfc_pool + k_nfc_decomp_at[mid];
        u32 units = k_nfc_decomp[mid] >> 21, n = 0;
        for (u32 i = 0; i < units; ++i) {
            u32 u = p[i];
            if (u - 0xD800 < 0x400) { u = 0x10000 + ((u - 0xD800) << 10) + (p[i + 1] - 0xDC00); ++i; }
            to[n++] = u;
        }
        return n;
    }
    return 0;
}

u32 nfc(const u32* in, u32 count, u32* out, u32 cap) {
    // Decompose.
    u32 n = 0;
    for (u32 i = 0; i < count; ++i) {
        u32 to[4];
        u32 k = nfc_decompose(in[i], to);
        if (k == 0) { to[0] = in[i]; k = 1; }
        if (n + k > cap) return ~0u;
        for (u32 j = 0; j < k; ++j) out[n++] = to[j];
    }
    if (n == 0) return 0;
    // Each run of combining marks into the order of their classes, equal ones as they came.
    for (u32 i = 1; i < n; ++i) {
        u32 cp = out[i], cc = combining_class(cp);
        if (cc == 0) continue;
        u32 j = i;
        while (j > 0 && combining_class(out[j - 1]) > cc) { out[j] = out[j - 1]; --j; }
        out[j] = cp;
    }
    // Compose: each code point onto the last starter, unless something between them blocks it
    // (a starter, or a mark of its class or higher).
    u32 starter = 0, w = 1;
    u32 last = combining_class(out[0]) ? 256 : 0; // the class of what stands between, 0 for nothing
    for (u32 i = 1; i < n; ++i) {
        u32 cp = out[i], cc = combining_class(cp);
        u32 both = (last < cc || last == 0) ? compose(out[starter], cp) : 0;
        if (both) { out[starter] = both; continue; }
        if (cc == 0) starter = w;
        last = cc;
        out[w++] = cp;
    }
    return w;
}

} // namespace kv
