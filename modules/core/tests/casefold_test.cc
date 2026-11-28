// Case folding (utf8.h, engine slice 15 P4): the table against CaseFolding.txt itself, its
// version and every C and S line; what F and T lines do not do; strings folded, compared and
// hashed without regard to case; bytes that are not UTF-8 kept.
#include "korvid/core/hash.h"
#include "korvid/core/path.h"
#include "korvid/core/test.h"
#include "korvid/core/utf8.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void test_casefold(kv::TestCtx& c) {
    using namespace kv;
    c.begin("casefold");

    // The file the table was made from: the same version, and every mapping it has.
    char path[1100];
    test_source_path(path, sizeof path, "modules/core/data/CaseFolding.txt");
    FILE* f = fopen(path, "rb");
    KV_CHECK(c, f != nullptr);
    u32 lines = 0, wrong = 0, simple_only = 0;
    char version[32] = "";
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            if (!version[0] && sscanf(line, "# CaseFolding-%31[0-9.].txt", version) == 1) {
                usize n = strlen(version);
                if (n && version[n - 1] == '.') version[n - 1] = 0;
            }
            unsigned from = 0, to = 0;
            char status = 0;
            if (sscanf(line, "%x; %c; %x;", &from, &status, &to) != 3) continue;
            if (status == 'C' || status == 'S') { ++lines; if (utf8_fold_cp(from) != to) ++wrong; }
            else if (status == 'F' || status == 'T') { // full and Turkic: not ours, unless a C or S line says so too
                ++simple_only;
            }
        }
        fclose(f);
    }
    KV_CHECK(c, !strcmp(version, utf8_fold_version()) && !strcmp(utf8_fold_version(), "16.0.0"));
    KV_CHECK(c, lines == 1484 && wrong == 0 && simple_only > 0);

    // Full and Turkic folding are not done: ß and İ stay what they are; ẞ folds to ß (S), not "ss".
    KV_CHECK(c, utf8_fold_cp(0x00DF) == 0x00DF && utf8_fold_cp(0x0130) == 0x0130 && utf8_fold_cp(0x1E9E) == 0x00DF);
    KV_CHECK(c, utf8_fold_cp('A') == 'a' && utf8_fold_cp('z') == 'z' && utf8_fold_cp(0x212A) == 'k' && utf8_fold_cp(0x10FFFF) == 0x10FFFF);

    // Strings.
    LocalPath out;
    utf8_fold("Rocks/ROCK.png", 14, out);
    KV_CHECK(c, !strcmp(out.c_str(), "rocks/rock.png"));
    utf8_fold("\xC3\x89T\xC3\x89/Caf\xC3\x89", 11, out); // ÉTÉ/CafÉ
    KV_CHECK(c, !strcmp(out.c_str(), "\xC3\xA9t\xC3\xA9/caf\xC3\xA9"));
    utf8_fold("\xE2\x84\xAA", 3, out); // KELVIN SIGN: three bytes become one
    KV_CHECK(c, !strcmp(out.c_str(), "k"));
    utf8_fold("A\xFF" "B", 3, out); // a byte that is not UTF-8: kept
    KV_CHECK(c, out.len() == 3 && !memcmp(out.c_str(), "a\xFF" "b", 3));
    utf8_fold("x\xEF\xBF\xBDY", 5, out); // a real U+FFFD folds as itself
    KV_CHECK(c, !strcmp(out.c_str(), "x\xEF\xBF\xBDy"));

    KV_CHECK(c, utf8_fold_equal("Rocks/ROCK.png", "rocks/rock.png") && utf8_fold_equal("\xE2\x84\xAA", "K"));
    KV_CHECK(c, !utf8_fold_equal("rocks/rock.png", "rocks/rock.pn") && !utf8_fold_equal("a", "ab") && !utf8_fold_equal("\xC3\x9F", "ss"));
    KV_CHECK(c, utf8_fold_hash("Rocks/ROCK.png") == hash_str("rocks/rock.png") && utf8_fold_hash("\xE2\x84\xAA") == utf8_fold_hash("K"));

    // Any length: 5,000 bytes folded whole.
    LocalPath big, low;
    for (u32 i = 0; i < 1000; ++i) big.append("ABCD/");
    utf8_fold(big.c_str(), big.len(), low);
    KV_CHECK(c, low.len() == 5000 && !strncmp(low.c_str(), "abcd/abcd/", 10) && utf8_fold_equal(big.c_str(), low.c_str()));
}
