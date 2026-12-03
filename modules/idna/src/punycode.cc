// Korvid idna: Punycode, RFC 3492's two procedures with its parameters for IDNA and the
// overflow checks its section 6.4 asks for.
#include "korvid/idna/idna.h"

namespace kv {

namespace {

constexpr u32 kBase = 36, kTMin = 1, kTMax = 26, kSkew = 38, kDamp = 700;
constexpr u32 kInitialBias = 72, kInitialN = 128;
constexpr u32 kMaxCp = 0x10FFFF;

bool is_scalar(u32 cp) { return cp <= kMaxCp && !(cp >= 0xD800 && cp <= 0xDFFF); }

char digit_char(u32 d) { return (char)(d < 26 ? 'a' + d : '0' + (d - 26)); }

// 0 to 35, or kBase for a byte that is no digit. Letters of either case.
u32 digit_value(char ch) {
    if (ch >= 'a' && ch <= 'z') return (u32)(ch - 'a');
    if (ch >= 'A' && ch <= 'Z') return (u32)(ch - 'A');
    if (ch >= '0' && ch <= '9') return (u32)(ch - '0') + 26;
    return kBase;
}

u32 adapt(u32 delta, u32 points, bool first) {
    delta = first ? delta / kDamp : delta / 2;
    delta += delta / points;
    u32 k = 0;
    while (delta > ((kBase - kTMin) * kTMax) / 2) { delta /= kBase - kTMin; k += kBase; }
    return k + (kBase - kTMin + 1) * delta / (delta + kSkew);
}

u32 threshold(u32 k, u32 bias) { return k <= bias ? kTMin : k >= bias + kTMax ? kTMax : k - bias; }

} // namespace

bool punycode_encode(const u32* cps, u32 count, char* out, u32 cap, u32* len) {
    if (len) *len = 0;
    if (cap) out[0] = 0;
    u32 n = 0; // bytes written
    auto put = [&](char ch) { if (n + 1 >= cap) return false; out[n++] = ch; return true; };
    u32 basic = 0;
    for (u32 i = 0; i < count; ++i) {
        if (!is_scalar(cps[i])) return false;
        if (cps[i] < 0x80) { if (!put((char)cps[i])) return false; ++basic; }
    }
    u32 handled = basic;
    if (basic && !put('-')) return false;
    u32 code = kInitialN, delta = 0, bias = kInitialBias;
    while (handled < count) {
        u32 next = kMaxCp + 1; // the least code point not yet handled
        for (u32 i = 0; i < count; ++i) if (cps[i] >= code && cps[i] < next) next = cps[i];
        if (next - code > (0xFFFFFFFFu - delta) / (handled + 1)) return false; // overflow
        delta += (next - code) * (handled + 1);
        code = next;
        for (u32 i = 0; i < count; ++i) {
            if (cps[i] < code && ++delta == 0) return false; // overflow
            if (cps[i] != code) continue;
            u32 q = delta;
            for (u32 k = kBase;; k += kBase) {
                u32 t = threshold(k, bias);
                if (q < t) break;
                if (!put(digit_char(t + (q - t) % (kBase - t)))) return false;
                q = (q - t) / (kBase - t);
            }
            if (!put(digit_char(q))) return false;
            bias = adapt(delta, handled + 1, handled == basic);
            delta = 0;
            ++handled;
        }
        ++delta;
        ++code;
    }
    if (n >= cap) return false;
    out[n] = 0;
    if (len) *len = n;
    return true;
}

bool punycode_decode(const char* text, u32 len, u32* out, u32 cap, u32* count) {
    *count = 0;
    for (u32 i = 0; i < len; ++i) if ((u8)text[i] >= 0x80) return false;
    // What comes before the last hyphen is the basic code points, as they are.
    u32 basic = 0;
    for (u32 i = len; i > 0; --i) if (text[i - 1] == '-') { basic = i - 1; break; }
    u32 n = 0;
    for (u32 i = 0; i < basic; ++i) {
        if (n == cap) return false;
        out[n++] = (u8)text[i];
    }
    u32 code = kInitialN, at = 0, bias = kInitialBias;
    for (u32 in = basic ? basic + 1 : 0; in < len;) {
        u32 old = at, w = 1;
        for (u32 k = kBase;; k += kBase) {
            if (in == len) return false; // ends inside a number
            u32 d = digit_value(text[in++]);
            if (d == kBase) return false;
            if (d > (0xFFFFFFFFu - at) / w) return false; // overflow
            at += d * w;
            u32 t = threshold(k, bias);
            if (d < t) break;
            if (w > 0xFFFFFFFFu / (kBase - t)) return false; // overflow
            w *= kBase - t;
        }
        bias = adapt(at - old, n + 1, old == 0);
        if (at / (n + 1) > 0xFFFFFFFFu - code) return false; // overflow
        code += at / (n + 1);
        at %= n + 1;
        if (!is_scalar(code) || code < 0x80) return false; // a basic code point is never written as a number
        if (n == cap) return false;
        for (u32 i = n; i > at; --i) out[i] = out[i - 1];
        out[at++] = code;
        ++n;
    }
    *count = n;
    return true;
}

} // namespace kv
