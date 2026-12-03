// Names with the small tables (idna.h): the scripts the list holds converted, the rest
// refused with the code point that needs idna_full, and every answer held to the full
// tables': over Unicode's IdnaTestV2.txt, every line, and under a fuzz loop.
#include "korvid/idna/idna.h"
#include "korvid/idna_full/module.h"
#include "korvid/idna_small/module.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/utf8.h"
#include "../../idna_full/tests/idna_test_file.h"
#include <string.h>

namespace {

using namespace kv;

void use(const IdnaTables& t) { idna_use(nullptr); idna_use(&t); }

bool gives(const char* name, const char* want) {
    LocalPath out;
    const char* why = nullptr;
    bool ok = idna_to_ascii(name, out, &why) && !strcmp(out.c_str(), want);
    if (!ok) KV_ERROR("test", "\"%s\": \"%s\" (%s), wanted \"%s\"", name, out.c_str(), why ? why : "", want);
    return ok;
}

bool refused(const char* name, i32 code, const char* part) {
    LocalPath out;
    const char* why = nullptr;
    i32 err = 0;
    bool ok = !idna_to_ascii(name, out, &why, &err) && out.empty() && err == code && why && strstr(why, part) != nullptr;
    if (!ok) KV_ERROR("test", "\"%s\": \"%s\", %s (%s); wanted %s with \"%s\"", name, out.c_str(), os_error_name(err), why ? why : "", os_error_name(code), part);
    return ok;
}

bool shows(const char* name, const char* want) {
    LocalPath out;
    idna_to_unicode(name, out);
    if (strcmp(out.c_str(), want)) KV_ERROR("test", "\"%s\" shown as \"%s\", wanted \"%s\"", name, out.c_str(), want);
    return !strcmp(out.c_str(), want);
}

// The small tables' answer for `name` against the full ones'. True when it is the same
// name, or a refusal as beyond the tables, or a refusal the full tables make too.
// *answered: the small tables converted it.
bool agrees(const char* name, bool* answered) {
    LocalPath small, full;
    i32 small_err = 0, full_err = 0;
    bool s = idna_to_ascii(name, small, nullptr, &small_err);
    use(k_idna_full);
    bool f = idna_to_ascii(name, full, nullptr, &full_err);
    use(k_idna_small);
    *answered = s;
    if (s) return f && !strcmp(small.c_str(), full.c_str());
    if (small_err == Err::NotSupported) return true;
    return small_err == Err::Invalid && !f;
}

const char* const kSeeds[] = {
    "example.com", "b\xC3\xBC" "cher.example", "xn--bcher-kva.example", "fa\xC3\x9F.de", "\xE4\xBE\x8B\xE3\x81\x88.jp",
    "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xAC\xCE\xB4\xCE\xB1.gr", "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xBC\xD0\xB5\xD1\x80.\xD1\x80\xD1\x84", "\xED\x95\x9C\xEA\xB5\xAD.kr",
    "\xD7\x90\xD7\x91.example", "cafe\xCC\x81.fr", "\xEF\xBC\xA1\xEF\xBC\xA2\xE3\x80\x82jp", "xn--r8jz45g.jp.", "\xCF\x83\xCF\x82.gr", "\xC3\x85\xC3\x98.dk",
};

} // namespace

void test_idna_small(kv::TestCtx& c) {
    using namespace kv;
    c.begin("idna, small tables");
    use(k_idna_small);
    KV_CHECK(c, !strcmp(idna_tables(), "small") && !strcmp(k_idna_small.version, "16.0.0") && !strcmp(k_idna_small.version, k_idna_full.version));
    KV_CHECK(c, k_idna_small.rank == 1 && k_idna_small.simple_count > 100 && !k_idna_small.full);

    // What the list holds: Latin with its accents, Greek, Cyrillic, Chinese, Japanese,
    // Korean. Capitals fold; ß stays itself.
    KV_CHECK(c, gives("b\xC3\xBC" "cher.example", "xn--bcher-kva.example") && gives("B\xC3\x9C" "CHER.Example.", "xn--bcher-kva.example."));
    KV_CHECK(c, gives("fa\xC3\x9F.de", "xn--fa-hia.de") && gives("\xE4\xBE\x8B\xE3\x81\x88.jp", "xn--r8jz45g.jp") && gives("\xED\x95\x9C\xEA\xB5\xAD.kr", "xn--3e0b707e.kr"));
    KV_CHECK(c, gives("\xCE\x95\xCE\xBB\xCE\xBB\xCE\xAC\xCE\xB4\xCE\xB1.gr", "xn--hxakic4aa.gr") && gives("\xD0\x9F\xD0\xA0\xD0\x98\xD0\x9C\xD0\x95\xD0\xA0.\xD1\x80\xD1\x84", "xn--e1afmkfd.xn--p1ai"));
    KV_CHECK(c, gives("www.\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2.example", "www.xn--o3cw4h.example")); // Thai, where no mark is in the word
    KV_CHECK(c, gives("xn--bcher-kva.example", "xn--bcher-kva.example") && gives("XN--R8JZ45G.JP", "xn--r8jz45g.jp") && gives("plain.example", "plain.example"));

    // What it does not: refused as beyond the tables, with the code point, never guessed.
    // Hebrew and Arabic (the bidi rule), Thai and Devanagari words with vowel signs or tone
    // marks (combining marks: a Thai word of plain letters converts), a letter and its
    // accent typed apart, a full-width letter, the ideographic full stop, final sigma (which
    // folding would change and UTS 46 does not).
    KV_CHECK(c, refused("\xD7\x90\xD7\x91.example", Err::NotSupported, "label 1 (\"\xD7\x90\xD7\x91\"): U+05D0 needs idna_full"));
    KV_CHECK(c, refused("www.\xE0\xB8\x97\xE0\xB8\xB5\xE0\xB9\x88.example", Err::NotSupported, "label 2 (\"\xE0\xB8\x97\xE0\xB8\xB5\xE0\xB9\x88\"): U+0E35 needs idna_full") && refused("\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7.in", Err::NotSupported, "needs idna_full"));
    KV_CHECK(c, refused("cafe\xCC\x81.fr", Err::NotSupported, "U+0301 needs idna_full") && refused("\xEF\xBD\x86" "a\xC3\x9F.de", Err::NotSupported, "U+FF46 needs idna_full"));
    KV_CHECK(c, refused("a\xE3\x80\x82" "b", Err::NotSupported, "U+3002") && refused("\xCF\x83\xCF\x82.gr", Err::NotSupported, "U+03C2"));
    KV_CHECK(c, refused("xn--4dbc.example", Err::NotSupported, "label 1 (\"xn--4dbc\"): U+05D0 needs idna_full") && refused("a\xC2\x80.b", Err::NotSupported, "U+0080"));
    // What is no name with any tables is said to be that.
    KV_CHECK(c, refused("-b\xC3\xBC" "cher.example", Err::Invalid, "hyphen at its start or end") && refused("b\xC3\xBC--x.example", Err::Invalid, "third and fourth"));
    KV_CHECK(c, refused("b\xC3\xBC" "cher_.example", Err::Invalid, "not a letter, a digit or a hyphen") && refused("b\xC3\xBC..example", Err::Invalid, "label 2 (\"\"): an empty label"));
    KV_CHECK(c, refused("xn--b.example", Err::Invalid, "not valid Punycode") && refused("xn--abc-.example", Err::Invalid, "nothing beyond ASCII") && refused("a.b\xFF", Err::Invalid, "not UTF-8"));
    KV_CHECK(c, refused("xn--bcher-kva\xC3\xBC.example", Err::Invalid, "not ASCII"));
    // But never while a code point the list has not is in the label: the full tables might
    // map it to ASCII (a circled O, here, which makes this bücher's Punycode again) or drop
    // it (a soft hyphen), and then the label is another label. Found by the fuzz loop.
    KV_CHECK(c, refused("xn--b\xE2\x93\x84" "ch-kva.example", Err::NotSupported, "U+24C4 needs idna_full"));
    // And a code point the list has may fold to ASCII: a long s inside an xn-- label is an s
    // by the time its Punycode is read, as the full tables have it. The fuzz loop's, too.
    KV_CHECK(c, gives("xn--bcher-\xC5\xBFva.example", "xn--bcher-sva.example"));
    KV_CHECK(c, gives("xn--bcher-\xE2\x84\xAAva.example", "xn--bcher-kva.example") && gives("\xC5\xBFtra\xC3\x9F" "e.de", "xn--strae-oqa.de"));
    {
        char longer[200];
        u32 k = 0;
        for (u32 i = 0; i < 60; ++i) longer[k++] = 'a';
        for (u32 i = 0; i < 10; ++i) { longer[k++] = (char)0xC2; longer[k++] = (char)0xAD; }
        longer[k] = 0;
        KV_CHECK(c, refused(longer, Err::NotSupported, "U+00AD needs idna_full"));
    }
    char name[400];
    u32 n = 0;
    for (u32 i = 0; i < 64; ++i) n += (u32)utf8_encode(0xE9, name + n);
    name[n] = 0;
    KV_CHECK(c, refused(name, Err::Invalid, "longer than 63 bytes"));

    // For showing: a label the list can answer for is decoded, another stays.
    KV_CHECK(c, shows("xn--bcher-kva.Example", "b\xC3\xBC" "cher.example") && shows("xn--4dbc.xn--r8jz45g", "xn--4dbc.\xE4\xBE\x8B\xE3\x81\x88") && shows("xn--b.x", "xn--b.x"));

    // Unicode's file, every line: converted exactly as the full tables do and as the file
    // has it, or refused as beyond the tables, or refused where the file refuses.
    u32 wrong = 0, answered = 0, beyond = 0, taken_by_file = 0, skipped = 0;
    char version[32];
    u32 lines = idna_each_line([&](const IdnaLine& l) {
        LocalPath out;
        i32 err = 0;
        bool ok = idna_to_ascii(l.source, out, nullptr, &err), same = false, want = idna_line_accepted(l);
        bool held = agrees(l.source, &same);
        bool plain = true; // a name the ASCII path answers with no table
        for (const char* p = l.source; *p; ++p) if ((u8)*p >= 0x80) plain = false;
        if (strstr(l.source, "xn--") || strstr(l.source, "XN--") || strstr(l.source, "Xn--") || strstr(l.source, "xN--")) plain = false;
        if (want && !plain) ++taken_by_file;
        if (ok) { if (!plain) ++answered; held = held && want && !strcmp(out.c_str(), l.ascii); }
        else if (err == Err::NotSupported) ++beyond;
        else held = held && !want;
        if (!held && wrong++ < 10) KV_ERROR("test", "IdnaTestV2.txt:%u \"%s\": %s \"%s\", the file has %s \"%s\"", l.number, l.source, ok ? "taken as" : os_error_name(err), out.c_str(), want ? "taken as" : "refused", l.ascii);
    }, &skipped, version);
    KV_INFO("test", "IdnaTestV2.txt with the small tables: %u lines; of the %u names beyond ASCII the file takes, %u converted; %u lines refused as beyond the tables",
            lines, taken_by_file, answered, beyond);
    KV_CHECK(c, !strcmp(version, k_idna_small.version) && !strcmp(version, utf8_fold_version()));
    KV_CHECK(c, lines > 6000 && wrong == 0 && answered > 20 && beyond > 1000);

    // Fuzz: never a crash, and never an answer the full tables do not give.
    TestFuzz f("idna_small");
    u64 taken = 0, differ = 0;
    while (f.more()) {
        char text[400];
        u32 len = 0;
        for (u32 parts = 1 + f.below(3); parts; --parts) {
            const char* seed = kSeeds[f.below(sizeof kSeeds / sizeof kSeeds[0])];
            u32 sn = (u32)strlen(seed);
            if (len + sn + 1 < 300) { memcpy(text + len, seed, sn); len += sn; if (parts > 1) text[len++] = '.'; }
        }
        for (u32 edits = f.below(4); edits && len; --edits) {
            u32 at = f.below(len);
            switch (f.below(4)) {
            case 0: text[at] = (char)f.below(256); break;
            case 1: memmove(text + at, text + at + 1, len - at - 1); --len; break;
            case 2: if (len < 390) { memmove(text + at + 1, text + at, len - at); text[at] = "-.xn-AZ09_ "[f.below(11)]; ++len; } break;
            default:
                if (len < 390) {
                    char enc[KV_UTF8_MAX_BYTES];
                    u32 cp = f.below(4) ? f.below(0x3100) : f.below(0x110000);
                    u32 k = (u32)utf8_encode(cp, enc);
                    while (at < len && ((u8)text[at] & 0xC0) == 0x80) ++at;
                    memmove(text + at + k, text + at, len - at);
                    memcpy(text + at, enc, k);
                    len += k;
                }
                break;
            }
        }
        text[len] = 0;
        bool same = false;
        if (!agrees(text, &same) && differ++ < 5) KV_ERROR("test", "fuzz: \"%s\": the small tables and the full disagree", text);
        if (same) ++taken;
        LocalPath shown;
        idna_to_unicode(text, shown);
    }
    if (f.on) {
        KV_INFO("test", "fuzz idna_small: %llu rounds, %llu names taken", (unsigned long long)f.rounds, (unsigned long long)taken);
        KV_CHECK(c, taken > 0 && f.rounds > taken);
    }
    KV_CHECK(c, differ == 0);

    // Every code point, alone as a label: the same answer from both, or beyond the tables.
    u32 alone_wrong = 0, alone = 0;
    for (u32 cp = 0x80; cp < 0x110000; ++cp) {
        if (cp >= 0xD800 && cp < 0xE000) continue;
        char label[8];
        label[utf8_encode(cp, label)] = 0;
        bool same = false;
        if (!agrees(label, &same) && alone_wrong++ < 5) KV_ERROR("test", "U+%04X: the small tables and the full disagree", cp);
        if (same) ++alone;
    }
    KV_INFO("test", "the small tables answer for %u code points of 1,112,064", alone);
    KV_CHECK(c, alone_wrong == 0 && alone > 100000);
    idna_use(nullptr);
}
