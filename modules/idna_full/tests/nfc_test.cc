// NFC (src/nfc.cc, reached as the tables' record has it): Unicode's NormalizationTest.txt,
// every line, and every code point the file's first part does not list, which NFC must
// leave alone.
#include "korvid/idna/tables.h"
#include "korvid/idna_full/module.h"
#include "korvid/core/test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

using namespace kv;

struct Seq { u32 at[32]; u32 n = 0; };

bool nfc_is(const Seq& in, const Seq& want) {
    u32 out[128];
    u32 n = k_idna_full.full->nfc(in.at, in.n, out, 128);
    return n == want.n && memcmp(out, want.at, n * sizeof(u32)) == 0;
}

} // namespace

void test_nfc(kv::TestCtx& c) {
    using namespace kv;
    c.begin("nfc");
    KV_CHECK(c, k_idna_full.full && k_idna_full.full->nfc);

    char path[1100];
    test_source_path(path, sizeof path, "modules/idna_full/data/NormalizationTest.txt");
    FILE* f = fopen(path, "rb");
    KV_CHECK(c, f != nullptr);
    static u8 listed[0x110000 / 8 + 1]; // the code points part 1 has a line for
    u32 lines = 0, wrong = 0, part = 0;
    char version[32] = "";
    if (f) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            if (!version[0]) sscanf(line, "# NormalizationTest-%31[0-9.]", version);
            if (line[0] == '@') { sscanf(line, "@Part%u", &part); continue; }
            if (line[0] == '#' || line[0] == '\n') continue;
            Seq col[5];
            u32 at = 0;
            for (char* p = line; *p && *p != '#' && at < 5;) {
                if (*p == ';') { ++at; ++p; continue; }
                if (*p == ' ') { ++p; continue; }
                char* end = nullptr;
                u32 cp = (u32)strtoul(p, &end, 16);
                if (end == p) break;
                if (col[at].n < 32) col[at].at[col[at].n++] = cp;
                p = end;
            }
            if (at < 5) continue;
            ++lines;
            if (part == 1 && col[0].n == 1) listed[col[0].at[0] / 8] |= (u8)(1u << (col[0].at[0] % 8));
            // c2 == toNFC(c1) == toNFC(c2) == toNFC(c3); c4 == toNFC(c4) == toNFC(c5)
            bool ok = nfc_is(col[0], col[1]) && nfc_is(col[1], col[1]) && nfc_is(col[2], col[1]) && nfc_is(col[3], col[3]) && nfc_is(col[4], col[3]);
            if (!ok && wrong++ < 5) KV_ERROR("test", "NormalizationTest.txt: %s", line);
        }
        fclose(f);
    }
    size_t vn = strlen(version);
    if (vn && version[vn - 1] == '.') version[vn - 1] = 0;
    KV_CHECK(c, !strcmp(version, k_idna_full.version) && !strcmp(version, "16.0.0"));
    KV_CHECK(c, lines > 19000 && wrong == 0);

    // Every other code point is itself in NFC.
    u32 changed = 0, unlisted = 0;
    for (u32 cp = 0; cp < 0x110000; ++cp) {
        if (cp >= 0xD800 && cp < 0xE000) continue;
        if (listed[cp / 8] & (1u << (cp % 8))) continue;
        ++unlisted;
        u32 out[4];
        if (k_idna_full.full->nfc(&cp, 1, out, 4) != 1 || out[0] != cp) ++changed;
    }
    KV_CHECK(c, unlisted > 1000000 && changed == 0);

    // The work is bounded by the room given: four code points each is always enough, and
    // less is said, not overrun.
    u32 in[4] = {0x1F82, 0x1F82, 0xD55C, 0x0041}, out[16];
    KV_CHECK(c, k_idna_full.full->nfc(in, 4, out, 16) == 4 && memcmp(in, out, sizeof in) == 0);
    KV_CHECK(c, k_idna_full.full->nfc(in, 4, out, 8) == ~0u && k_idna_full.full->nfc(in, 0, out, 0) == 0);
}
