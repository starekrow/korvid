// Names with the full tables (idna.h): every line of Unicode's IdnaTestV2.txt, the rules
// one at a time with the words each refusal gives, the same file again with the small
// tables linked beside the full, and a fuzz loop.
#include "korvid/idna/idna.h"
#include "korvid/idna_full/module.h"
#include "korvid/idna_small/module.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/utf8.h"
#include "idna_test_file.h"
#include <string.h>

namespace {

using namespace kv;

bool gives(const char* name, const char* want) {
    LocalPath out;
    const char* why = nullptr;
    i32 err = 0;
    bool ok = idna_to_ascii(name, out, &why, &err) && !strcmp(out.c_str(), want);
    if (!ok) KV_ERROR("test", "\"%s\": \"%s\" (%s), wanted \"%s\"", name, out.c_str(), why ? why : "", want);
    return ok;
}

bool refused(const char* name, const char* part) {
    LocalPath out;
    const char* why = nullptr;
    i32 err = 0;
    bool ok = !idna_to_ascii(name, out, &why, &err) && out.empty() && err == Err::Invalid && why && strstr(why, part) != nullptr;
    if (!ok) KV_ERROR("test", "\"%s\": \"%s\", %s (%s); wanted Invalid with \"%s\"", name, out.c_str(), os_error_name(err), why ? why : "", part);
    return ok;
}

bool shows(const char* name, const char* want) {
    LocalPath out;
    idna_to_unicode(name, out);
    if (strcmp(out.c_str(), want)) KV_ERROR("test", "\"%s\" shown as \"%s\", wanted \"%s\"", name, out.c_str(), want);
    return !strcmp(out.c_str(), want);
}

// The whole file: each name taken or refused as the file says, the taken ones with its
// answer; and each answer shown again as the file's Unicode form.
void whole_file(TestCtx& c) {
    u32 wrong = 0, taken = 0, shown_wrong = 0, skipped = 0;
    char version[32];
    u32 lines = idna_each_line([&](const IdnaLine& l) {
        LocalPath out, shown;
        const char* why = nullptr;
        i32 err = 0;
        bool ok = idna_to_ascii(l.source, out, &why, &err);
        bool want = idna_line_accepted(l);
        if (ok != want || (ok && strcmp(out.c_str(), l.ascii) != 0) || (!ok && err != Err::Invalid)) {
            if (wrong++ < 10) KV_ERROR("test", "IdnaTestV2.txt:%u \"%s\": %s \"%s\" (%s), the file has %s \"%s\"", l.number, l.source, ok ? "taken as" : "refused", out.c_str(), why, want ? "taken as" : "refused", l.ascii);
        }
        if (!ok) return;
        ++taken;
        if (l.unicode_errors) return;
        idna_to_unicode(l.ascii, shown);
        if (strcmp(shown.c_str(), l.unicode) != 0 && shown_wrong++ < 10) KV_ERROR("test", "IdnaTestV2.txt:%u \"%s\" shown as \"%s\", the file has \"%s\"", l.number, l.ascii, shown.c_str(), l.unicode);
    }, &skipped, version);
    KV_INFO("test", "IdnaTestV2.txt: %u lines, %u names taken, %u lines left out (not UTF-8's to carry)", lines, taken, skipped);
    KV_CHECK(c, !strcmp(version, k_idna_full.version) && !strcmp(version, utf8_fold_version()));
    KV_CHECK(c, lines > 6000 && skipped < lines / 20 && taken > 500 && wrong == 0 && shown_wrong == 0);
}

const char* const kSeeds[] = {
    "example.com", "b\xC3\xBC" "cher.example", "xn--bcher-kva.example", "fa\xC3\x9F.de", "\xE4\xBE\x8B\xE3\x81\x88.jp",
    "\xD7\x90\xD7\x91.example", "a\xCC\x80.\xD7\x90\xCC\x88", "\xD9\x85\xD8\xAB\xD8\xA7\xD9\x84.\xD8\xA5\xD8\xAE\xD8\xAA\xD8\xA8\xD8\xA7\xD8\xB1",
    "\xE0\xA4\x95\xE0\xA5\x8D\xE2\x80\x8D\xE0\xA4\xB7.in", "\xEF\xBC\xA1\xEF\xBC\xA2\xEF\xBC\xA3\xE3\x80\x82jp", "xn--4db.xn--0ca.", "a.b.c.d.",
    "\xCF\x83\xCF\x82.gr", "\xED\x95\x9C\xEA\xB5\xAD.kr", "\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB.kr", "xn--fa-hia.de", "\xF0\x9F\x98\x80.example",
};

} // namespace

void test_uts46(kv::TestCtx& c) {
    using namespace kv;
    c.begin("idna, full tables");
    idna_use(&k_idna_full);
    KV_CHECK(c, !strcmp(idna_tables(), "full") && !strcmp(k_idna_full.version, "16.0.0") && k_idna_full.rank == 2);

    // The design's own names.
    KV_CHECK(c, gives("b\xC3\xBC" "cher.example", "xn--bcher-kva.example") && gives("B\xC3\x9C" "CHER.Example", "xn--bcher-kva.example"));
    KV_CHECK(c, gives("\xE4\xBE\x8B\xE3\x81\x88.jp", "xn--r8jz45g.jp") && gives("fa\xC3\x9F.de", "xn--fa-hia.de") && gives("xn--bcher-kva.example", "xn--bcher-kva.example"));
    // What the small tables refuse and these map: a full-width letter, a letter and its
    // accent typed apart, the ideographic full stop for a dot.
    KV_CHECK(c, gives("\xEF\xBD\x86" "a\xC3\x9F.de", "xn--fa-hia.de") && gives("cafe\xCC\x81.fr", "xn--caf-dma.fr") && gives("a\xE3\x80\x82" "b", "a.b"));
    // Right-to-left, and a joiner where it joins.
    KV_CHECK(c, gives("\xD7\x90\xD7\x91.example", "xn--4dbc.example") && gives("\xE0\xA4\x95\xE0\xA5\x8D\xE2\x80\x8D\xE0\xA4\xB7.in", "xn--11b2ezcw70k.in"));
    // The root's dot is kept, with a name beyond ASCII as with one within.
    KV_CHECK(c, gives("b\xC3\xBC" "cher.example.", "xn--bcher-kva.example.") && gives("XN--BCHER-KVA.example.", "xn--bcher-kva.example."));

    // Each rule's refusal, in words.
    KV_CHECK(c, refused("a\xE2\x80\x8D" "b.example", "label 1") && refused("a\xE2\x80\x8D" "b.example", "zero width joiner"));
    KV_CHECK(c, refused("x.\xCC\x81" "a", "label 2") && refused("x.\xCC\x81" "a", "combining mark"));
    KV_CHECK(c, refused("\xD7\x90" "a.example", "label 1") && refused("1\xD7\x90.example", "right-to-left"));
    KV_CHECK(c, refused("a.\xEF\xBF\xBD", "label 2: U+FFFD may not be in a name") && refused("a\xC2\x80.b", "label 1: U+0080 may not be in a name"));
    KV_CHECK(c, refused("xn--a.example", "label 1 (\"xn--a\"): U+0080 may not be in a name") && refused("xn--b.example", "not valid Punycode"));
    KV_CHECK(c, refused("xn--abc-.example", "nothing beyond ASCII") && refused("xn--.example", "nothing beyond ASCII"));
    KV_CHECK(c, refused("xn--caf-dma\xC3\xA9.fr", "not ASCII") && refused("xn--cafe-yvc.fr", "normal form")); // e and its accent apart, inside Punycode
    KV_CHECK(c, gives("xn--Bcher-KVA.example", "xn--bcher-kva.example")); // the name is mapped before its Punycode is read: capitals in it are small by then
    KV_CHECK(c, refused("-b\xC3\xBC" "cher.example", "hyphen at its start or end") && refused("b\xC3\xBC--x.example", "third and fourth"));
    KV_CHECK(c, refused("b\xC3\xBC" "cher_.example", "not a letter, a digit or a hyphen") && refused("b\xC3\xBC..example", "label 2 (\"\"): an empty label"));
    KV_CHECK(c, refused("a.b\xFF", "not UTF-8") && refused("\xE2\x80\x8B", "an empty label")); // a zero width space is dropped: nothing is left
    char name[1200];
    u32 n = 0;
    for (u32 i = 0; i < 64; ++i) n += (u32)utf8_encode(0xE9, name + n);
    name[n] = 0;
    KV_CHECK(c, refused(name, "longer than 63 bytes as Punycode"));
    n = 0;
    for (u32 i = 0; i < 300; ++i) { n += (u32)utf8_encode(0xFDFA, name + n); } // 18 code points each
    name[n] = 0;
    KV_CHECK(c, refused(name, "longer than 253 bytes"));

    // For showing: an xn-- label that decodes and passes becomes what it stands for; one
    // that does not, and every other label, stays (lower-cased where it is ASCII).
    KV_CHECK(c, shows("xn--bcher-kva.Example", "b\xC3\xBC" "cher.example") && shows("XN--R8JZ45G.jp.", "\xE4\xBE\x8B\xE3\x81\x88.jp."));
    KV_CHECK(c, shows("xn--a.xn--bcher-kva", "xn--a.b\xC3\xBC" "cher") && shows("xn--b.example", "xn--b.example") && shows("B\xC3\x9C" "cher.xn--fa-hia", "B\xC3\x9C" "cher.fa\xC3\x9F"));
    // The bidi rule is the whole name's: beside a right-to-left label, one that starts with
    // a digit is not shown as what it stands for.
    KV_CHECK(c, shows("xn--0-sfa.com", "0\xC3\xA0.com") && shows("xn--0-sfa.xn--4db", "xn--0-sfa.\xD7\x90"));
    KV_CHECK(c, shows("not a name at all!", "not a name at all!") && shows("a.b\xFF", "a.b\xFF") && shows("", ""));

    whole_file(c);

    // The same with the small tables linked too: whichever is installed first, the full
    // ones are in use.
    idna_use(nullptr);
    idna_use(&k_idna_small);
    KV_CHECK(c, !strcmp(idna_tables(), "small"));
    idna_use(&k_idna_full);
    KV_CHECK(c, !strcmp(idna_tables(), "full"));
    idna_use(&k_idna_small);
    KV_CHECK(c, !strcmp(idna_tables(), "full"));
    whole_file(c);

    // Fuzz: names of the kinds above with bytes changed, dropped and added. Never a crash;
    // a name taken is ASCII within DNS's lengths, converts to itself, and comes back from
    // being shown.
    TestFuzz f("idna_full");
    u64 taken = 0, wrong = 0;
    while (f.more()) {
        char text[400];
        u32 len = 0;
        for (u32 parts = 1 + f.below(3); parts; --parts) {
            const char* seed = kSeeds[f.below(sizeof kSeeds / sizeof kSeeds[0])];
            u32 sn = (u32)strlen(seed);
            if (len + sn + 1 < 300) { memcpy(text + len, seed, sn); len += sn; if (parts > 1) text[len++] = '.'; }
        }
        for (u32 edits = f.below(5); edits && len; --edits) {
            u32 at = f.below(len);
            switch (f.below(4)) {
            case 0: text[at] = (char)f.below(256); break;
            case 1: memmove(text + at, text + at + 1, len - at - 1); --len; break;
            case 2: if (len < 390) { memmove(text + at + 1, text + at, len - at); text[at] = "-.xn-AZ09_ "[f.below(11)]; ++len; } break;
            default:
                if (len < 390) { // a code point from somewhere: mostly low, sometimes anywhere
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
        LocalPath out, again, shown;
        const char* why = nullptr;
        i32 err = 0;
        idna_to_unicode(text, shown);
        if (!idna_to_ascii(text, out, &why, &err)) {
            if (!out.empty() || err != Err::Invalid || !why || !why[0]) ++wrong;
            continue;
        }
        ++taken;
        bool ok = out.len() >= 1 && out.len() <= 254;
        u32 run = 0, total = out.len();
        if (ok && out.c_str()[total - 1] == '.') --total;
        ok = ok && total <= 253;
        for (u32 i = 0; ok && i < total; ++i) {
            char ch = out.c_str()[i];
            if (ch == '.') { ok = run > 0; run = 0; continue; }
            ok = ++run <= 63 && ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-');
        }
        ok = ok && run > 0 && idna_to_ascii(out.c_str(), again) && !strcmp(again.c_str(), out.c_str());
        idna_to_unicode(out.c_str(), shown);
        ok = ok && idna_to_ascii(shown.c_str(), again) && !strcmp(again.c_str(), out.c_str());
        if (!ok && wrong++ < 5) KV_ERROR("test", "fuzz: \"%s\" taken as \"%s\"", text, out.c_str());
    }
    if (f.on) {
        KV_INFO("test", "fuzz idna_full: %llu rounds, %llu names taken", (unsigned long long)f.rounds, (unsigned long long)taken);
        KV_CHECK(c, taken > 0 && f.rounds > taken);
    }
    KV_CHECK(c, wrong == 0);
    idna_use(nullptr);
}
