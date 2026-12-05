// The effect format: a file written and read back; strings once each; a refused file says why.
#include "korvid/mok/eok.h"
#include "korvid/core/test.h"
#include <string.h>

void test_eok(kv::TestCtx& c) {
    using namespace kv;
    c.begin("eok");
    EokBuilder b;
    EokEmitter e{};
    e.name = b.str("smoke");
    e.texture = b.str("fx/smoke.ktex");
    e.rate = 12.0f;
    e.size_over_life.count = 2;
    e.size_over_life.t[1] = 1.0f;
    b.emitters.push(e);
    e.name = b.str("sparks");
    e.texture = b.str("fx/smoke.ktex"); // the same path: one string
    b.emitters.push(e);
    Array<u8> file;
    eok_write(b, "torch", file);
    EokView v;
    const char* why = nullptr;
    KV_CHECK(c, eok_read(file.data, file.len, &v, &why));
    KV_CHECK(c, v.header->emitters == 2 && !strcmp(v.str(v.header->name), "torch") && !strcmp(v.str(v.emitters[1].name), "sparks"));
    KV_CHECK(c, v.emitters[0].texture == v.emitters[1].texture && !strcmp(v.str(v.emitters[0].texture), "fx/smoke.ktex") && v.emitters[0].rate == 12.0f);
    // Refused: a short file, another magic, a bad size.
    KV_CHECK(c, !eok_read(file.data, 8, &v, &why) && why);
    file[0] ^= 1;
    KV_CHECK(c, !eok_read(file.data, file.len, &v, &why) && !strcmp(why, "not an .eok"));
    file[0] ^= 1;
    file.push(0);
    KV_CHECK(c, !eok_read(file.data, file.len, &v, &why));
    file.free();
    b.emitters.free();
    b.strings.free();
}
