// Unicode's IdnaTestV2.txt, a line at a time: what idna_full's and idna_small's tests both
// read (and idna's, for its labels). The file's columns are UTS 46's toUnicode and toASCII
// with every check on; the engine's rules are those but for one thing, which
// idna_line_accepted knows: one dot at a name's end is the root's, and is kept.
#pragma once
#include "korvid/core/test.h"
#include "korvid/core/utf8.h"
#include <stdio.h>
#include <string.h>

namespace kv {

struct IdnaLine {
    u32  number = 0;            // the line in the file
    char source[1024];          // the name, UTF-8
    char unicode[1024];         // toUnicode
    char ascii[1024];           // toASCII, nontransitional
    bool unicode_errors = false;
    bool ascii_errors   = false;
    bool only_lengths   = false; // every toASCII error is DNS's lengths (A4_1, A4_2)
};

namespace idna_test_detail {

// One column into `out` as UTF-8: spaces trimmed, \uXXXX and \x{X} read, "" the empty
// string. False if it holds what UTF-8 cannot (half a surrogate pair) or a NUL.
inline bool column(const char* from, const char* end, char* out, usize cap, bool* blank) {
    while (from < end && (*from == ' ' || *from == '\t')) ++from;
    while (end > from && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) --end;
    *blank = from == end;
    usize n = 0;
    out[0] = 0;
    if (end - from == 2 && from[0] == '"' && from[1] == '"') return true;
    while (from < end) {
        u32 cp = 0;
        bool escaped = false;
        if (from[0] == '\\' && from + 1 < end && (from[1] == 'u' || from[1] == 'x')) {
            const char* p = from + 2;
            u32 digits = 0;
            if (from[1] == 'x' && p < end && *p == '{') {
                for (++p; p < end && *p != '}'; ++p, ++digits) cp = cp * 16 + (u32)(*p <= '9' ? *p - '0' : (*p | 0x20) - 'a' + 10);
                ++p;
            } else {
                for (; digits < 4 && p < end; ++p, ++digits) cp = cp * 16 + (u32)(*p <= '9' ? *p - '0' : (*p | 0x20) - 'a' + 10);
            }
            from = p;
            escaped = true;
            if (cp >= 0xD800 && cp < 0xDC00 && from + 6 <= end && from[0] == '\\' && from[1] == 'u') { // a pair
                u32 low = 0;
                for (u32 i = 2; i < 6; ++i) low = low * 16 + (u32)(from[i] <= '9' ? from[i] - '0' : (from[i] | 0x20) - 'a' + 10);
                if (low >= 0xDC00 && low < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00); from += 6; }
            }
            if ((cp >= 0xD800 && cp < 0xE000) || cp == 0) return false;
        }
        if (n + KV_UTF8_MAX_BYTES + 1 > cap) return false;
        if (escaped) n += utf8_encode(cp, out + n);
        else out[n++] = *from++;
    }
    out[n] = 0;
    return true;
}

// A status column: whether it lists any error, and whether all it lists are DNS's lengths.
inline void status(const char* from, const char* end, bool* blank, bool* errors, bool* only_lengths) {
    *blank = true; *errors = false; *only_lengths = true;
    for (const char* p = from; p < end; ++p) {
        if (*p == '[') *blank = false;
        if ((*p >= 'A' && *p <= 'Z') && (p == from || !(p[-1] >= 'A' && p[-1] <= 'Z'))) {
            *errors = true;
            if (!(p + 3 < end && p[0] == 'A' && p[1] == '4' && p[2] == '_')) *only_lengths = false;
        }
    }
    if (!*errors) *only_lengths = false;
}

} // namespace idna_test_detail

// Calls fn(const IdnaLine&) for every test line of the file. Returns how many; *skipped
// counts the lines UTF-8 cannot carry (half a surrogate pair, a NUL), which the file says
// such an implementation leaves out. `version` (32 bytes) gets the file's Unicode version.
template <class F>
u32 idna_each_line(F fn, u32* skipped, char* version) {
    using namespace idna_test_detail;
    char path[1100];
    test_source_path(path, sizeof path, "modules/idna_full/data/IdnaTestV2.txt");
    FILE* f = fopen(path, "rb");
    *skipped = 0;
    version[0] = 0;
    if (!f) return 0;
    static char text[16384];
    static IdnaLine l;
    u32 lines = 0, number = 0;
    while (fgets(text, sizeof text, f)) {
        ++number;
        if (!version[0]) sscanf(text, "# Version: %31[0-9.]", version);
        char* hash = strchr(text, '#');
        if (hash) *hash = 0;
        const char* col[8];
        u32 cols = 0;
        col[cols++] = text;
        for (char* p = text; *p && cols < 8; ++p) if (*p == ';') col[cols++] = p + 1;
        if (cols < 5) continue;
        col[cols] = text + strlen(text) + 1;
        bool blank = false, unicode_blank = false, status_blank = false, ascii_blank = false, ascii_status_blank = false;
        l = IdnaLine{};
        l.number = number;
        bool fits = column(col[0], col[1] - 1, l.source, sizeof l.source, &blank)
                 && column(col[1], col[2] - 1, l.unicode, sizeof l.unicode, &unicode_blank)
                 && column(col[3], col[4] - 1, l.ascii, sizeof l.ascii, &ascii_blank);
        if (!fits) { ++*skipped; continue; }
        bool lengths;
        status(col[2], col[3] - 1, &status_blank, &l.unicode_errors, &lengths);
        status(col[4], col[5] - 1, &ascii_status_blank, &l.ascii_errors, &l.only_lengths);
        if (unicode_blank) strcpy(l.unicode, l.source);
        if (ascii_blank) strcpy(l.ascii, l.unicode);
        if (ascii_status_blank) { l.ascii_errors = l.unicode_errors; l.only_lengths = false; }
        ++lines;
        fn(l);
    }
    fclose(f);
    return lines;
}

// Whether the engine's rules take the line's name. The file's answer, but for the root's
// dot: UTS 46 with VerifyDnsLength refuses `a.b.` for its empty last label, and the engine
// keeps one dot at the end. So a line whose only errors are DNS's lengths is taken when
// its answer, without that dot, is within them.
inline bool idna_line_accepted(const IdnaLine& l) {
    if (!l.ascii_errors) return true;
    if (!l.only_lengths) return false;
    usize n = strlen(l.ascii);
    if (n < 2 || l.ascii[n - 1] != '.' || n - 1 > 253) return false;
    u32 run = 0;
    for (usize i = 0; i < n; ++i) {
        if (l.ascii[i] != '.') { if (++run > 63) return false; continue; }
        if (run == 0) return false;
        run = 0;
    }
    return true;
}

} // namespace kv
