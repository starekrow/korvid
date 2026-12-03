// Korvid idna: names (idna.h). The short path for an ASCII name, the tables in use, the
// rules for a name beyond ASCII with the small tables and with the full ones (UTS 46,
// nontransitional, Unicode 16.0.0's revision), and the refusal of what is beyond them.
#include "korvid/idna/idna.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/utf8.h"
#include "korvid/idna/tables.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kLabelMax = 63;  // DNS: bytes in a label
constexpr u32 kNameMax  = 253; // and in a name, as text, without the root's dot

constinit const IdnaTables k_none = {};
constinit const IdnaTables* g_tables = &k_none;
constinit u32 g_told = 0; // the log has said, once, that a name needed tables this program has not

// Why the last conversion on this thread failed, when the words need a label in them.
thread_local char t_why[200];

char lower(char ch) { return ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch; }

bool has_ace_prefix(const char* label, u32 len) {
    return len >= 4 && lower(label[0]) == 'x' && lower(label[1]) == 'n' && label[2] == '-' && label[3] == '-';
}

// One label of a name: where it is, and its number from 1, for the words.
struct Label { const char* text; u32 len; u32 number; };

// `label 2 ("xn--a"): <what>`. The label is shown cut at a character if it is long.
const char* why_label(const Label& l, const char* what) {
    char shown[64];
    u32 n = l.len < 40 ? l.len : 40;
    while (n > 0 && n < l.len && ((u8)l.text[n] & 0xC0) == 0x80) --n; // not mid-character
    memcpy(shown, l.text, n);
    shown[n] = 0;
    format(t_why, sizeof t_why, "label %u (\"%s%s\"): %s", l.number, shown, n < l.len ? "..." : "", what);
    return t_why;
}

bool fail(PathBuf& out, const char** why, i32* err, i32 code, const char* words) {
    out.clear();
    if (why) *why = words;
    if (err) *err = code;
    return false;
}

// The STD3 ASCII rules, the hyphen rules and a label's length, for a label that is ASCII
// and not Punycode. Null when it passes, else what it breaks.
const char* check_ascii_label(const char* s, u32 len) {
    if (len == 0) return "an empty label";
    if (len > kLabelMax) return "longer than 63 bytes";
    for (u32 i = 0; i < len; ++i) {
        char ch = lower(s[i]);
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return "a character that is not a letter, a digit or a hyphen";
    }
    if (s[0] == '-' || s[len - 1] == '-') return "a hyphen at its start or end";
    if (len >= 4 && s[2] == '-' && s[3] == '-') return "hyphens in its third and fourth places, which only xn-- may have";
    return nullptr;
}

// Calls fn(label) for each label of `name` (n bytes), split at '.', until one says false.
// A dot at the very end is the root's: no label follows it.
template <class F>
bool each_label(const char* name, u32 n, F fn) {
    u32 number = 1;
    for (u32 start = 0; start <= n;) {
        u32 end = start;
        while (end < n && name[end] != '.') ++end;
        if (start == n && n > 0 && name[n - 1] == '.' && number > 1) break; // the root
        if (!fn(Label{name + start, end - start, number++})) return false;
        start = end + 1;
    }
    return true;
}

// A name that is all ASCII with no xn-- label: lower-cased and checked, no table touched.
bool ascii_to_ascii(const char* name, u32 n, PathBuf& out, const char** why, i32* err) {
    const char* broke = nullptr;
    if (!each_label(name, n, [&](const Label& l) {
            const char* what = check_ascii_label(l.text, l.len);
            if (what) broke = why_label(l, what);
            return what == nullptr;
        }))
        return fail(out, why, err, Err::Invalid, broke);
    u32 text_len = n && name[n - 1] == '.' ? n - 1 : n;
    if (text_len > kNameMax) return fail(out, why, err, Err::Invalid, "the name is longer than 253 bytes");
    out.set(name, n);
    for (char* p = out.data(); *p; ++p) *p = lower(*p);
    return true;
}

// What the name needs and this program has not, said once in the log.
bool beyond_tables(const char* name, PathBuf& out, const char** why, i32* err, const char* words) {
    if (atomic_exchange(&g_told, 1u, MO_RELAXED) == 0) {
        if (g_tables->rank == 0)
            KV_WARN("idna", "'%s' is not an ASCII name, and this program links no Unicode tables for names: "
                    "add idna_small (Latin, Greek, Cyrillic, Chinese, Japanese, Korean) or idna_full (every name) to its module's deps", name);
        else
            KV_WARN("idna", "'%s' is beyond the %s tables this program links (%s): add idna_full to its module's deps", name, g_tables->name, words);
    }
    return fail(out, why, err, Err::NotSupported, words);
}


// ---- names beyond ASCII ------------------------------------------------------------------

// The most code points of a name at any step. A name DNS takes is at most 253 code points
// when it is done, and NFC's decomposed form on the way there at most four times that, so
// a name that overflows this is too long whatever else it is.
constexpr u32 kCpMax = 1024;
constexpr const char* kTooLong = "the name is longer than 253 bytes";

thread_local char t_what[96];

// why_label for a label held as code points.
const char* why_cps(u32 number, const u32* l, u32 n, const char* what) {
    char text[kLabelMax * KV_UTF8_MAX_BYTES + 8];
    u32 len = 0;
    for (u32 i = 0; i < n && len + KV_UTF8_MAX_BYTES < sizeof text; ++i) len += utf8_encode(l[i], text + len);
    return why_label(Label{text, len, number}, what);
}

const char* what_cp(u32 cp, const char* words) {
    format(t_what, sizeof t_what, "U+%04X %s", cp, words);
    return t_what;
}

bool all_ascii(const u32* l, u32 n) {
    for (u32 i = 0; i < n; ++i) if (l[i] >= 0x80) return false;
    return true;
}

// What a finished label must be whatever the tables: not empty, its ASCII small letters,
// digits and hyphens, and the hyphens in their places. Null when it is.
const char* check_shape(const u32* l, u32 n) {
    if (n == 0) return "an empty label";
    for (u32 i = 0; i < n; ++i) {
        u32 cp = l[i];
        if (cp >= 0x80 || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') || cp == '-') continue;
        if (cp >= 'A' && cp <= 'Z') return "a capital letter in what its Punycode stands for";
        return "a character that is not a letter, a digit or a hyphen";
    }
    if (l[0] == '-' || l[n - 1] == '-') return "a hyphen at its start or end";
    if (n >= 4 && l[2] == '-' && l[3] == '-') return "hyphens in its third and fourth places, which only xn-- may have";
    return nullptr;
}

// A finished label as DNS has it, on the end of `out`: as it is when it is ASCII, else
// xn-- and its Punycode. Null, or what is wrong.
const char* emit_label(const u32* l, u32 n, PathBuf& out) {
    if (all_ascii(l, n)) {
        if (n > kLabelMax) return "longer than 63 bytes";
        for (u32 i = 0; i < n; ++i) out.append((char)l[i]);
        return nullptr;
    }
    char text[kLabelMax - 4 + 1];
    u32 len = 0;
    if (!punycode_encode(l, n, text, sizeof text, &len)) return "longer than 63 bytes as Punycode";
    out.append("xn--");
    out.append(text, len);
    return nullptr;
}

// What an xn-- label (`n` code points, the xn-- included, lower case) stands for, in
// `to` (room for kLabelMax). Null, or what is wrong: none of it needs a table to know.
const char* decode_ace(const u32* l, u32 n, u32* to, u32* count) {
    if (n > kLabelMax) return "longer than 63 bytes";
    char text[kLabelMax];
    for (u32 i = 4; i < n; ++i) {
        if (l[i] >= 0x80) return "xn-- and a character that is not ASCII";
        text[i - 4] = (char)l[i];
    }
    if (!punycode_decode(text, n - 4, to, kLabelMax, count)) return "not valid Punycode";
    if (*count == 0 || all_ascii(to, *count)) return "Punycode that stands for nothing beyond ASCII";
    return nullptr;
}

bool starts_ace(const u32* l, u32 n) { return n >= 4 && (l[0] | 0x20) == 'x' && (l[1] | 0x20) == 'n' && l[2] == '-' && l[3] == '-'; }

// ---- with the small tables ---------------------------------------------------------------

bool in_small(u32 cp) {
    const u32* r = g_tables->simple;
    u32 lo = 0, hi = g_tables->simple_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2, first = r[mid] & 0x1FFFFF;
        if (cp < first) hi = mid;
        else if (cp > first + (r[mid] >> 21)) lo = mid + 1;
        else return true;
    }
    return false;
}

// One label (UTF-8 as it came) under the small tables' promise: every code point beyond
// ASCII is one the list has, so folding it is all UTS 46 would do, and neither NFC nor the
// bidi and joiner rules can have anything to say. The finished label in `to` (room for
// kLabelMax). Null when it is done; else what is wrong, with *beyond set when the answer
// is "this needs idna_full" and not "this is no name".
const char* small_label(const Label& label, u32* to, u32* count, bool* beyond) {
    *beyond = false;
    // Before anything is called wrong: a code point the list has not is one the full tables
    // might map to ASCII or drop, and then every judgement below could be another. That is
    // theirs to say.
    for (u32 at = 0, step; at < label.len; at += step) {
        u32 cp = utf8_decode(label.text + at, label.len - at, &step);
        if (cp >= 0x80 && !in_small(cp)) { *beyond = true; return what_cp(cp, "needs idna_full"); }
    }
    u32 l[kLabelMax + 1], n = 0;
    for (u32 at = 0, step; at < label.len; at += step) {
        u32 cp = utf8_decode(label.text + at, label.len - at, &step);
        if (n == kLabelMax) return "longer than 63 bytes";
        l[n++] = cp < 0x80 ? (u32)lower((char)cp) : utf8_fold_cp(cp);
    }
    // Folded first, as UTS 46 maps first: a long s or a Kelvin sign inside an xn-- label is
    // its ASCII letter by the time the Punycode is read.
    if (starts_ace(l, n)) {
        if (const char* what = decode_ace(l, n, to, count)) return what;
        for (u32 i = 0; i < *count; ++i) {
            if (to[i] < 0x80) continue;
            if (!in_small(to[i]) || utf8_fold_cp(to[i]) != to[i]) { *beyond = true; return what_cp(to[i], "needs idna_full"); }
        }
    } else {
        memcpy(to, l, n * sizeof(u32));
        *count = n;
    }
    return check_shape(to, *count);
}

bool small_to_ascii(const char* name, u32 n, PathBuf& out, const char** why, i32* err) {
    const char* broke = nullptr;
    bool beyond = false;
    bool ok = each_label(name, n, [&](const Label& l) {
        u32 to[kLabelMax], count = 0;
        const char* what = small_label(l, to, &count, &beyond);
        if (!what) what = emit_label(to, count, out);
        if (what) { broke = why_label(l, what); return false; }
        if (l.text + l.len < name + n) out.append('.');
        return true;
    });
    if (!ok) return beyond ? beyond_tables(name, out, why, err, broke) : fail(out, why, err, Err::Invalid, broke);
    if (out.len() - (name[n - 1] == '.' ? 1u : 0u) > kNameMax) return fail(out, why, err, Err::Invalid, kTooLong);
    return true;
}

// ---- with the full tables: UTS 46 --------------------------------------------------------

u32 bidi_of(const IdnaFull& t, u32 cp) { return t.classes(cp) & kIdnaBidiMask; }
u32 join_of(const IdnaFull& t, u32 cp) { return (t.classes(cp) >> kIdnaJoinShift) & kIdnaJoinMask; }

// UTS 46's validity criteria for one label, as it will be (4.1, with CheckHyphens,
// CheckJoiners and UseSTD3ASCIIRules; the bidi rule is the whole name's, below). `decoded`:
// it came out of Punycode, so nothing has mapped or normalized it. Null when it passes.
const char* check_label(const IdnaFull& t, const u32* l, u32 n, bool decoded) {
    if (const char* what = check_shape(l, n)) return what;
    for (u32 i = 0; i < n; ++i) {
        u32 to[kIdnaMapMax];
        if (l[i] >= 0x80 && t.map(l[i], to) != kIdnaValid) return what_cp(l[i], "may not be in a name");
    }
    if (t.classes(l[0]) & kIdnaMark) return what_cp(l[0], "is a combining mark, which a label may not start with");
    if (decoded) {
        u32 normal[kLabelMax * 4];
        u32 count = t.nfc(l, n, normal, kLabelMax * 4);
        if (count != n || memcmp(normal, l, n * sizeof(u32)) != 0) return "what its Punycode stands for is not in normal form (NFC)";
    }
    // The joiners, each only where it joins something (RFC 5892, appendix A.1 and A.2).
    for (u32 i = 0; i < n; ++i) {
        if (l[i] != 0x200C && l[i] != 0x200D) continue;
        if (i > 0 && (t.classes(l[i - 1]) & kIdnaVirama)) continue;
        if (l[i] == 0x200D) return "a zero width joiner (U+200D) where it joins nothing";
        u32 before = i, after = i + 1;
        while (before > 0 && join_of(t, l[before - 1]) == kJoinT) --before;
        while (after < n && join_of(t, l[after]) == kJoinT) ++after;
        u32 left = before > 0 ? join_of(t, l[before - 1]) : (u32)kJoinNone;
        u32 right = after < n ? join_of(t, l[after]) : (u32)kJoinNone;
        if (!((left == kJoinL || left == kJoinD) && (right == kJoinR || right == kJoinD))) return "a zero width non-joiner (U+200C) where it parts nothing";
    }
    return nullptr;
}

bool has_rtl(const IdnaFull& t, const u32* l, u32 n) {
    for (u32 i = 0; i < n; ++i) {
        u32 b = bidi_of(t, l[i]);
        if (b == kBidiR || b == kBidiAL || b == kBidiAN) return true;
    }
    return false;
}

// The bidi rule (RFC 5893, section 2), which every label of a name with a right-to-left
// label must meet. Null when this one does.
const char* check_bidi(const IdnaFull& t, const u32* l, u32 n) {
    u32 first = bidi_of(t, l[0]);
    bool rtl = first == kBidiR || first == kBidiAL;
    if (!rtl && first != kBidiL) return "in a right-to-left name, a label that starts with neither a letter of either direction";
    u32 end = n;
    while (end > 0 && bidi_of(t, l[end - 1]) == kBidiNSM) --end;
    u32 last = end > 0 ? bidi_of(t, l[end - 1]) : (u32)kBidiOther;
    bool en = false, an = false;
    for (u32 i = 0; i < n; ++i) {
        u32 b = bidi_of(t, l[i]);
        en |= b == kBidiEN;
        an |= b == kBidiAN;
        bool common = b == kBidiEN || b == kBidiES || b == kBidiCS || b == kBidiET || b == kBidiON || b == kBidiBN || b == kBidiNSM;
        if (rtl ? !(common || b == kBidiR || b == kBidiAL || b == kBidiAN) : !(common || b == kBidiL))
            return what_cp(l[i], rtl ? "runs left to right in a right-to-left label" : "runs right to left in a left-to-right label");
    }
    if (rtl) {
        if (!(last == kBidiR || last == kBidiAL || last == kBidiEN || last == kBidiAN)) return "a right-to-left label that ends with neither a letter nor a digit";
        if (en && an) return "a right-to-left label with both European and Arabic digits";
    } else if (!(last == kBidiL || last == kBidiEN)) {
        return "in a right-to-left name, a left-to-right label that ends with neither a letter nor a digit";
    }
    return nullptr;
}

bool full_to_ascii(const IdnaFull& t, const char* name, u32 n, PathBuf& out, const char** why, i32* err) {
    // Map (UTS 46, 4 step 1), then NFC (step 2), over the whole name.
    u32 a[kCpMax], b[kCpMax], an = 0;
    u32 number = 1;
    for (u32 at = 0, step; at < n; at += step) {
        u32 cp = utf8_decode(name + at, n - at, &step);
        u32 to[kIdnaMapMax];
        i32 m = t.map(cp, to);
        if (m == kIdnaIgnored) continue;
        if (m == kIdnaDisallowed) {
            format(t_why, sizeof t_why, "label %u: U+%04X may not be in a name", number, cp);
            return fail(out, why, err, Err::Invalid, t_why);
        }
        if (m == kIdnaValid) { to[0] = cp; m = 1; }
        if (an + (u32)m > kCpMax) return fail(out, why, err, Err::Invalid, kTooLong);
        for (i32 i = 0; i < m; ++i) { a[an++] = to[i]; if (to[i] == '.') ++number; }
    }
    u32 bn = t.nfc(a, an, b, kCpMax);
    if (bn == ~0u) return fail(out, why, err, Err::Invalid, kTooLong);

    // Each label (steps 3 and 4): what it stands for if it is xn--, and the criteria. The
    // finished labels go back into `a`, which the mapping is done with, one after another.
    struct Done { u16 at, n; };
    constexpr u32 kLabels = 128; // more than 253 bytes can hold
    Done done[kLabels];
    u32 labels = 0, used = 0;
    bool bidi = false, root = false;
    for (u32 start = 0; start <= bn;) {
        u32 end = start;
        while (end < bn && b[end] != '.') ++end;
        if (start == bn && bn > 0 && labels > 0) { root = true; break; } // the dot before was the root's
        const u32* l = b + start;
        u32 ln = end - start;
        u32 decoded[kLabelMax], count = 0;
        const char* what = nullptr;
        if (starts_ace(l, ln)) {
            what = decode_ace(l, ln, decoded, &count);
            if (!what) { l = decoded; ln = count; what = check_label(t, l, ln, true); }
        } else {
            what = check_label(t, l, ln, false);
        }
        if (what) return fail(out, why, err, Err::Invalid, why_cps(labels + 1, b + start, end - start, what));
        if (labels == kLabels || used + ln > kCpMax) return fail(out, why, err, Err::Invalid, kTooLong);
        memcpy(a + used, l, ln * sizeof(u32));
        done[labels++] = Done{(u16)used, (u16)ln};
        used += ln;
        bidi |= has_rtl(t, l, ln);
        start = end + 1;
    }
    for (u32 i = 0; i < labels; ++i) {
        const u32* l = a + done[i].at;
        const char* what = bidi ? check_bidi(t, l, done[i].n) : nullptr;
        if (!what) what = emit_label(l, done[i].n, out);
        if (what) return fail(out, why, err, Err::Invalid, why_cps(i + 1, l, done[i].n, what));
        if (i + 1 < labels || root) out.append('.');
    }
    if (out.len() - (root ? 1u : 0u) > kNameMax) return fail(out, why, err, Err::Invalid, kTooLong);
    return true;
}

// ---- for showing ---------------------------------------------------------------------------

// What the xn-- label `label` stands for, if it decodes and passes every check a label
// can be held to alone, in `to` (room for kLabelMax). False: it stays as it is.
bool shown_label(const Label& label, u32* to, u32* count) {
    if (!has_ace_prefix(label.text, label.len) || label.len > kLabelMax) return false;
    u32 l[kLabelMax];
    for (u32 i = 0; i < label.len; ++i) {
        if ((u8)label.text[i] >= 0x80) return false;
        l[i] = (u32)lower(label.text[i]);
    }
    if (decode_ace(l, label.len, to, count)) return false;
    if (g_tables->full) return check_label(*g_tables->full, to, *count, true) == nullptr;
    for (u32 i = 0; i < *count; ++i)
        if (to[i] >= 0x80 && (!in_small(to[i]) || utf8_fold_cp(to[i]) != to[i])) return false;
    return check_shape(to, *count) == nullptr;
}

// Whether a label as it came holds anything right-to-left, by itself or by what UTS 46
// would map it to: what makes the name one the bidi rule is about.
bool raw_rtl(const IdnaFull& t, const Label& label) {
    for (u32 at = 0, step; at < label.len; at += step) {
        u32 to[kIdnaMapMax];
        u32 cp = utf8_decode(label.text + at, label.len - at, &step);
        i32 m = t.map(cp, to);
        if (m <= 0) { to[0] = cp; m = 1; }
        if (has_rtl(t, to, (u32)m)) return true;
    }
    return false;
}

} // namespace

void idna_use(const IdnaTables* tables) {
    if (!tables) { g_tables = &k_none; return; }
    if (tables->rank >= g_tables->rank) g_tables = tables;
}

const char* idna_tables() { return g_tables->name; }

bool idna_to_ascii(const char* name, PathBuf& out, const char** why, i32* err) {
    out.clear();
    if (why) *why = "";
    if (!name || !*name) return fail(out, why, err, Err::Invalid, "an empty name");
    usize n = strnlen(name, (usize)kIdnaMaxName + 1);
    if (n > kIdnaMaxName) return fail(out, why, err, Err::Invalid, "the name is longer than 1,024 bytes");

    bool ascii = true;
    for (usize i = 0; i < n; ++i) if ((u8)name[i] >= 0x80) ascii = false;
    Label ace = {nullptr, 0, 0}; // the first xn-- label, if any
    if (ascii) each_label(name, (u32)n, [&](const Label& l) { if (has_ace_prefix(l.text, l.len)) { ace = l; return false; } return true; });
    if (ascii && !ace.text) return ascii_to_ascii(name, (u32)n, out, why, err);

    if (g_tables->rank == 0) {
        // No tables: what an xn-- label stands for cannot be checked. One that is not even
        // Punycode is refused for that, which needs no table to know.
        if (ascii) {
            u32 cps[kLabelMax], count = 0;
            if (ace.len > kLabelMax) return fail(out, why, err, Err::Invalid, why_label(ace, "longer than 63 bytes"));
            if (!punycode_decode(ace.text + 4, ace.len - 4, cps, kLabelMax, &count)) return fail(out, why, err, Err::Invalid, why_label(ace, "not valid Punycode"));
            return beyond_tables(name, out, why, err, why_label(ace, "what it stands for needs idna_small or idna_full to check"));
        }
        return beyond_tables(name, out, why, err, "a name that is not ASCII needs idna_small or idna_full");
    }
    if (!ascii && !utf8_valid(name, n)) return fail(out, why, err, Err::Invalid, "the name is not UTF-8");
    if (g_tables->full) return full_to_ascii(*g_tables->full, name, (u32)n, out, why, err);
    return small_to_ascii(name, (u32)n, out, why, err);
}

void idna_to_unicode(const char* name, PathBuf& out) {
    out.clear();
    if (!name) return;
    usize n = strnlen(name, (usize)kIdnaMaxName + 1);
    // Too long to look at, or not text: as it came.
    if (n > kIdnaMaxName || !utf8_valid(name, n)) { out.set(name, n); return; }
    bool ascii = true;
    for (usize i = 0; i < n; ++i) if ((u8)name[i] >= 0x80) ascii = false;
    // With no tables nothing an xn-- label stands for can be checked, so each stays as it is.
    if (g_tables->rank == 0) {
        out.set(name, n);
        if (ascii) for (char* p = out.data(); *p; ++p) *p = lower(*p);
        return;
    }
    const IdnaFull* t = g_tables->full;
    u32 to[kLabelMax], count = 0;
    // The bidi rule is the whole name's: whether it applies is known only once every label
    // has been looked at.
    bool bidi = false;
    if (t) each_label(name, (u32)n, [&](const Label& l) {
        bidi |= shown_label(l, to, &count) ? has_rtl(*t, to, count) : raw_rtl(*t, l);
        return true;
    });
    each_label(name, (u32)n, [&](const Label& l) {
        if (shown_label(l, to, &count) && !(bidi && check_bidi(*t, to, count))) {
            char text[KV_UTF8_MAX_BYTES];
            for (u32 i = 0; i < count; ++i) out.append(text, utf8_encode(to[i], text));
        } else {
            bool plain = true;
            for (u32 i = 0; i < l.len; ++i) if ((u8)l.text[i] >= 0x80) plain = false;
            for (u32 i = 0; i < l.len; ++i) out.append(plain ? lower(l.text[i]) : l.text[i]);
        }
        if (l.text + l.len < name + n) out.append('.');
        return true;
    });
}

} // namespace kv
