// Punycode (idna.h): RFC 3492's sample strings, section 7.1, each way; what is refused; the
// overflow the RFC warns of.
#include "korvid/idna/idna.h"
#include "korvid/core/test.h"
#include "korvid/core/utf8.h"
#include "../../idna_full/tests/idna_test_file.h" // Unicode's IdnaTestV2.txt, a line at a time
#include <string.h>

namespace {

using namespace kv;

// RFC 3492, 7.1, (A) to (S): the text, and its Punycode. The RFC writes some digits in
// upper case, as an annotation this encoder does not make: (I) is given here in lower.
struct Sample { const char* name; const char* text; const char* puny; };
const Sample kSamples[] = {
    {"A Arabic (Egyptian)", "ليهمابتكلموشعربي؟", "egbpdaj6bu4bxfgehfvwxn"},
    {"B Chinese (simplified)", "他们为什么不说中文", "ihqwcrb4cv8a8dqg056pqjye"},
    {"C Chinese (traditional)", "他們爲什麽不說中文", "ihqwctvzc91f659drss3x8bo0yb"},
    {"D Czech", "Pročprostěnemluvíčesky", "Proprostnemluvesky-uyb24dma41a"},
    {"E Hebrew", "למההםפשוטלאמדבריםעברית", "4dbcagdahymbxekheh6e0a7fei0b"},
    {"F Hindi", "यहलोगहिन्दीक्योंनहींबोलसकतेहैं", "i1baa7eci9glrd9b2ae1bj0hfcgg6iyaf8o0a1dig0cd"},
    {"G Japanese", "なぜみんな日本語を話してくれないのか", "n8jok5ay5dzabd5bym9f0cm5685rrjetr6pdxa"},
    {"H Korean", "세계의모든사람들이한국어를이해한다면얼마나좋을까", "989aomsvi5e83db1d2a355cv1e0vak1dwrv93d5xbh15a0dt30a5jpsd879ccm6fea98c"},
    {"I Russian", "почемужеонинеговорятпорусски", "b1abfaaepdrnnbgefbadotcwatmq2g4l"},
    {"J Spanish", "PorquénopuedensimplementehablarenEspañol", "PorqunopuedensimplementehablarenEspaol-fmd56a"},
    {"K Vietnamese", "TạisaohọkhôngthểchỉnóitiếngViệt", "TisaohkhngthchnitingVit-kjcr8268qyxafd2f1b9g"},
    {"L 3<nen>B<gumi><kinpachi><sensei>", "3年" "B組金八先生", "3B-ww4c5e180e575a65lsy2b"},
    {"M <amuro><namie>-with-SUPER-MONKEYS", "安室奈美恵-with-SUPER-MONKEYS", "-with-SUPER-MONKEYS-pc58ag80a8qai00g7n9n"},
    {"N Hello-Another-Way-<sorezore><no><basho>", "Hello-Another-Way-それぞれの場所", "Hello-Another-Way--fc4qua05auwb3674vfr0b"},
    {"O <hitotsu><yane><no><shita>2", "ひとつ屋根の下" "2", "2-u9tlzr9756bt3uc0v"},
    {"P Maji<de>Koi<suru>5<byou><mae>", "MajiでKoiする" "5秒前", "MajiKoi5-783gue6qz075azm5e"},
    {"Q <pafii>de<runba>", "パフィー" "deルンバ", "de-jg4avhby1noc0d"},
    {"R <sono><supiido><de>", "そのスピードで", "d9juau41awczczp"},
    {"S -> $1.00 <-", "-> $1.00 <-", "-> $1.00 <--"},
};

u32 code_points(const char* text, u32* out, u32 cap) {
    u32 n = 0;
    while (u32 cp = utf8_next(text)) if (n < cap) out[n++] = cp;
    return n;
}

} // namespace

void test_punycode(kv::TestCtx& c) {
    c.begin("punycode");
    for (const Sample& s : kSamples) {
        u32 cps[128], back[128], n = code_points(s.text, cps, 128), got = 0, len = 0;
        char puny[256];
        bool enc = punycode_encode(cps, n, puny, sizeof puny, &len) && !strcmp(puny, s.puny) && len == strlen(s.puny);
        bool dec = punycode_decode(s.puny, (u32)strlen(s.puny), back, 128, &got) && got == n && !memcmp(back, cps, n * sizeof(u32));
        if (!enc || !dec) KV_ERROR("test", "RFC 3492 sample %s: encoded \"%s\", wanted \"%s\"; decoded %u code points of %u", s.name, puny, s.puny, got, n);
        KV_CHECK(c, enc && dec);
    }
    // The RFC's own spelling of (I), with a digit in upper case: digits decode in either case.
    u32 a[64], b[64], na = 0, nb = 0;
    KV_CHECK(c, punycode_decode("b1abfaaepdrnnbgefbaDotcwatmq2g4l", 32, a, 64, &na) && punycode_decode("b1abfaaepdrnnbgefbadotcwatmq2g4l", 32, b, 64, &nb));
    KV_CHECK(c, na == 28 && nb == 28 && !memcmp(a, b, 28 * sizeof(u32)));

    // Small ones by hand: bücher, and the ends of the range.
    u32 buecher[] = {'b', 0xFC, 'c', 'h', 'e', 'r'}, len = 0, n = 0;
    char out[64];
    KV_CHECK(c, punycode_encode(buecher, 6, out, sizeof out, &len) && !strcmp(out, "bcher-kva") && len == 9);
    KV_CHECK(c, punycode_decode("bcher-kva", 9, a, 64, &n) && n == 6 && a[1] == 0xFC && a[5] == 'r');
    u32 ends[] = {0x80, 0x10FFFF, 0xD7FF, 0xE000};
    KV_CHECK(c, punycode_encode(ends, 4, out, sizeof out, &len) && punycode_decode(out, len, a, 64, &n) && n == 4 && !memcmp(a, ends, sizeof ends));
    KV_CHECK(c, punycode_encode(nullptr, 0, out, sizeof out, &len) && len == 0 && out[0] == 0);       // nothing in, nothing out
    KV_CHECK(c, punycode_decode("", 0, a, 64, &n) && n == 0);
    u32 abc[] = {'a', 'b', 'c'};
    KV_CHECK(c, punycode_encode(abc, 3, out, sizeof out, &len) && !strcmp(out, "abc-"));               // all basic: they, and the hyphen
    KV_CHECK(c, punycode_decode("abc-", 4, a, 64, &n) && n == 3 && a[2] == 'c');

    // Refused to encode: what is no code point, and what does not fit, with nothing written past the room.
    u32 surrogate[] = {'a', 0xD800}, beyond[] = {0x110000};
    KV_CHECK(c, !punycode_encode(surrogate, 2, out, sizeof out) && !punycode_encode(beyond, 1, out, sizeof out));
    char small[9];
    memset(small, 'x', sizeof small);
    KV_CHECK(c, !punycode_encode(buecher, 6, small, 8) && small[8] == 'x'); // "bcher-kva" and its NUL need 10
    char exact[10];
    KV_CHECK(c, punycode_encode(buecher, 6, exact, 10) && !strcmp(exact, "bcher-kva") && !punycode_encode(buecher, 6, exact, 9));
    KV_CHECK(c, !punycode_encode(buecher, 6, out, 0));

    // Refused to decode: bytes that are not ASCII, a digit that is none, a number cut short,
    // more code points than there is room for, and what would be no code point.
    KV_CHECK(c, !punycode_decode("b\xC3\xBC" "cher", 7, a, 64, &n) && n == 0);
    KV_CHECK(c, !punycode_decode("bcher-kv!", 9, a, 64, &n) && !punycode_decode("bcher-kv.", 9, a, 64, &n) && !punycode_decode("bcher-k", 7, a, 64, &n));
    KV_CHECK(c, !punycode_decode("-abc", 4, a, 64, &n));       // a hyphen first: no basic part, and '-' is no digit (the RFC's reading; some decoders take it)
    KV_CHECK(c, !punycode_decode("b", 1, a, 64, &n) && punycode_decode("a", 1, a, 64, &n) && n == 1 && a[0] == 0x80); // one digit that asks for another; one that is whole
    KV_CHECK(c, !punycode_decode("bcher-kva", 9, a, 5, &n));   // six code points, room for five
    KV_CHECK(c, punycode_decode("bcher-kva", 9, a, 6, &n) && n == 6);
    // RFC 3492, 6.4: a decoder must not wrap around. Each of these counts past 32 bits or
    // past U+10FFFF before it is done.
    KV_CHECK(c, !punycode_decode("99999999", 8, a, 64, &n) && !punycode_decode("9999999999", 10, a, 64, &n) && !punycode_decode("99999a", 6, a, 64, &n));
    KV_CHECK(c, !punycode_decode("a-99999999999999", 16, a, 64, &n) && !punycode_decode("0000000000000000000000000000000000000000", 40, a, 64, &n));
    // A surrogate, written as a number: U+D800 is 55296, which after "a" is delta (55296-128)*2.
    u32 lone[] = {'a', 0xD7FF}, lone_len = 0;
    KV_CHECK(c, punycode_encode(lone, 2, out, sizeof out, &lone_len)); // the last before the surrogates...
    char next[64];
    memcpy(next, out, lone_len + 1);
    // ...and every one-character change to its digits either decodes to code points that are
    // all real ones, or is refused: never a surrogate handed back.
    u32 changed = 0, bad_cp = 0;
    for (u32 at = 2; at < lone_len; ++at) {
        for (char ch = '0'; ch <= 'z'; ++ch) {
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z'))) continue;
            char was = next[at];
            next[at] = ch;
            if (punycode_decode(next, lone_len, a, 64, &n)) { ++changed; for (u32 i = 0; i < n; ++i) if (a[i] > 0x10FFFF || (a[i] >= 0xD800 && a[i] <= 0xDFFF)) ++bad_cp; }
            next[at] = was;
        }
    }
    KV_CHECK(c, changed > 0 && bad_cp == 0);

    // There and back over every label beyond ASCII in Unicode's test file (its toUnicode
    // column, whether or not the label would pass as a name: Punycode is only an encoding).
    u32 labels = 0, lost = 0, skipped = 0;
    char version[32];
    u32 lines = idna_each_line([&](const IdnaLine& l) {
        static u32 cps[1024], back[1024];
        static char text[8192];
        const char* p = l.unicode;
        while (*p) {
            u32 count = 0;
            bool past = false;
            while (*p && *p != '.') { u32 cp = utf8_next(p); cps[count++] = cp; past |= cp >= 0x80; }
            if (*p == '.') ++p;
            if (!past) continue;
            ++labels;
            u32 made = 0, got = 0;
            bool ok = punycode_encode(cps, count, text, sizeof text, &made) && punycode_decode(text, made, back, 1024, &got)
                   && got == count && memcmp(cps, back, count * sizeof(u32)) == 0;
            if (!ok && lost++ < 5) KV_ERROR("test", "IdnaTestV2.txt:%u: a label of \"%s\" does not come back from Punycode", l.number, l.unicode);
        }
    }, &skipped, version);
    KV_CHECK(c, lines > 6000 && labels > 5000 && lost == 0);
}
