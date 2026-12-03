// Names with no table linked (idna.h, net slice 1 N10, N11): an ASCII name lower-cased and
// checked, each rule's refusal in words, and every name that is not ASCII refused by name.
#include "korvid/idna/idna.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

bool gives(const char* name, const char* want) {
    LocalPath out;
    const char* why = nullptr;
    i32 err = 0;
    bool ok = idna_to_ascii(name, out, &why, &err) && !strcmp(out.c_str(), want) && err == 0 && why && !why[0];
    if (!ok) KV_ERROR("test", "\"%s\": \"%s\" (%s), wanted \"%s\"", name, out.c_str(), why ? why : "", want);
    return ok;
}

// Refused with `code`, `out` empty, and words that have `part` in them.
bool refused(const char* name, i32 code, const char* part) {
    LocalPath out;
    out.set("left over");
    const char* why = nullptr;
    i32 err = 0;
    bool ok = !idna_to_ascii(name, out, &why, &err) && out.empty() && err == code && why && strstr(why, part) != nullptr;
    if (!ok) KV_ERROR("test", "\"%.60s\": \"%s\", %s (%s); wanted %s with \"%s\"", name ? name : "(null)", out.c_str(), os_error_name(err), why ? why : "", os_error_name(code), part);
    return ok;
}

} // namespace

void test_idna_ascii(kv::TestCtx& c) {
    c.begin("idna, ASCII");
    KV_CHECK(c, !strcmp(idna_tables(), "none"));

    // Lower-cased, and otherwise as it came; the root's dot kept.
    KV_CHECK(c, gives("example.com", "example.com") && gives("EXAMPLE.Com", "example.com") && gives("a", "a"));
    KV_CHECK(c, gives("api-2.eu-west.example.com", "api-2.eu-west.example.com") && gives("123.example", "123.example") && gives("a.b.c.d.e.f", "a.b.c.d.e.f"));
    KV_CHECK(c, gives("example.com.", "example.com.") && gives("localhost", "localhost") && gives("a-b", "a-b") && gives("a--b", "a--b"));

    // Each rule, with the label it is about and what it breaks.
    KV_CHECK(c, refused("", Err::Invalid, "empty name") && refused(nullptr, Err::Invalid, "empty name"));
    KV_CHECK(c, refused("a..b", Err::Invalid, "label 2 (\"\"): an empty label") && refused(".", Err::Invalid, "label 1") && refused(".a", Err::Invalid, "label 1"));
    KV_CHECK(c, refused("a.b..", Err::Invalid, "label 3") && refused("a..", Err::Invalid, "label 2"));
    KV_CHECK(c, refused("exa_mple.com", Err::Invalid, "label 1 (\"exa_mple\"): a character that is not a letter, a digit or a hyphen"));
    KV_CHECK(c, refused("a.b c.d", Err::Invalid, "label 2 (\"b c\")") && refused("a/b", Err::Invalid, "label 1") && refused("a:80", Err::Invalid, "label 1"));
    KV_CHECK(c, refused("user@example.com", Err::Invalid, "label 1") && refused("a.b*", Err::Invalid, "label 2") && refused("a\tb", Err::Invalid, "label 1"));
    KV_CHECK(c, refused("-a.com", Err::Invalid, "label 1 (\"-a\"): a hyphen at its start or end") && refused("a.b-.c", Err::Invalid, "label 2 (\"b-\")") && refused("-", Err::Invalid, "hyphen"));
    KV_CHECK(c, refused("ab--c.com", Err::Invalid, "third and fourth"));

    // DNS's lengths: 63 bytes a label, 253 a name, the root's dot not counted.
    char name[1200];
    memset(name, 'a', sizeof name);
    name[63] = 0;
    KV_CHECK(c, gives(name, name));
    name[63] = 'a'; name[64] = 0;
    KV_CHECK(c, refused(name, Err::Invalid, "longer than 63 bytes"));
    memset(name, 'a', sizeof name);
    for (u32 i = 63; i < 256; i += 64) name[i] = '.'; // 63.63.63.61 = 253
    name[253] = 0;
    KV_CHECK(c, strlen(name) == 253 && gives(name, name));
    name[253] = '.'; name[254] = 0;
    KV_CHECK(c, gives(name, name)); // and the root's dot
    name[253] = 'a'; name[254] = 0; // 63.63.63.62 = 254
    KV_CHECK(c, refused(name, Err::Invalid, "longer than 253 bytes"));
    // Past 1,024 bytes: refused before any work, whatever is in it.
    memset(name, 'a', sizeof name);
    name[1025] = 0;
    KV_CHECK(c, refused(name, Err::Invalid, "1,024"));
    // The words name a long label without printing all of it.
    memset(name, 'b', 200);
    name[10] = '_'; name[200] = 0;
    const char* why = nullptr;
    LocalPath out;
    KV_CHECK(c, !idna_to_ascii(name, out, &why) && strlen(why) < 200 && strstr(why, "...\")"));

    // The other way: an ASCII name is itself, lower-cased; never a failure.
    idna_to_unicode("EXAMPLE.com", out);
    KV_CHECK(c, !strcmp(out.c_str(), "example.com"));
    idna_to_unicode("not a name at all!", out);
    KV_CHECK(c, !strcmp(out.c_str(), "not a name at all!"));
    idna_to_unicode("", out);
    KV_CHECK(c, out.empty());
    idna_to_unicode(nullptr, out);
    KV_CHECK(c, out.empty());
}

void test_idna_no_tables(kv::TestCtx& c) {
    c.begin("idna, no tables");
    // A name that is not ASCII: refused, Err::NotSupported, with the two modules named (and
    // one line in the log, the first time, saying the same).
    KV_CHECK(c, refused("b\xC3\xBC" "cher.example", Err::NotSupported, "idna_small or idna_full"));
    KV_CHECK(c, refused("\xE4\xBE\x8B\xE3\x81\x88.jp", Err::NotSupported, "idna_small or idna_full"));
    KV_CHECK(c, refused("a.b\xFF", Err::NotSupported, "idna_small or idna_full")); // not UTF-8 either: the tables' rules say so, with tables
    // An xn-- label: what it stands for cannot be checked with no tables. Not Punycode at
    // all is known without them, and is the name's fault, not the program's.
    KV_CHECK(c, refused("xn--bcher-kva.example", Err::NotSupported, "label 1 (\"xn--bcher-kva\")"));
    KV_CHECK(c, refused("www.XN--BCHER-KVA.example", Err::NotSupported, "label 2"));
    KV_CHECK(c, refused("xn--b.example", Err::Invalid, "label 1 (\"xn--b\"): not valid Punycode"));
    KV_CHECK(c, refused("xn--a.example", Err::NotSupported, "label 1 (\"xn--a\")")); // Punycode, for U+0080: whether that may be in a name is the tables' to say
    KV_CHECK(c, refused("a.xn--!.example", Err::Invalid, "label 2 (\"xn--!\"): not valid Punycode"));
    // ASCII names go on working.
    KV_CHECK(c, gives("Still.Fine.example", "still.fine.example"));

    // For showing, with no tables: as it came.
    LocalPath out;
    idna_to_unicode("xn--bcher-kva.Example", out);
    KV_CHECK(c, !strcmp(out.c_str(), "xn--bcher-kva.example"));
    idna_to_unicode("b\xC3\xBC" "cher.Example", out);
    KV_CHECK(c, !strcmp(out.c_str(), "b\xC3\xBC" "cher.Example"));

    // idna_use: a record of a higher rank replaces a lower, never the other way; null is none again.
    static constinit const IdnaTables small = {"small", "16.0.0", 1}, full = {"full", "16.0.0", 2};
    idna_use(&small);
    KV_CHECK(c, !strcmp(idna_tables(), "small"));
    idna_use(&full);
    KV_CHECK(c, !strcmp(idna_tables(), "full"));
    idna_use(&small);
    KV_CHECK(c, !strcmp(idna_tables(), "full")); // whatever the order, the full ones win
    idna_use(nullptr);
    KV_CHECK(c, !strcmp(idna_tables(), "none"));
}
