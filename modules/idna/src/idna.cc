// Korvid idna: names (idna.h). The short path for an ASCII name, the tables in use, and the
// refusal of what is beyond them.
#include "korvid/idna/idna.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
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

} // namespace

void idna_use(const IdnaTables* tables) {
    if (!tables) { g_tables = &k_none; atomic_store(&g_told, 0u, MO_RELAXED); return; }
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
    // The tables' rules arrive with the table modules.
    return beyond_tables(name, out, why, err, "a name that is not ASCII");
}

void idna_to_unicode(const char* name, PathBuf& out) {
    out.clear();
    if (!name) return;
    usize n = strnlen(name, (usize)kIdnaMaxName + 1);
    out.set(name, n);
    if (n > kIdnaMaxName) return; // too long to look at: as it came
    // With no tables nothing an xn-- label stands for can be checked, so each stays as it is.
    bool ascii = true;
    for (usize i = 0; i < n; ++i) if ((u8)name[i] >= 0x80) ascii = false;
    if (ascii) for (char* p = out.data(); *p; ++p) *p = lower(*p);
}

} // namespace kv
