// The level file: a level written and read back, each section where it was put; a property
// read as each type; and the reader refusing what is wrong, each way it can be.
#include "korvid/lok/level.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

struct Aligned {
    u8* p = nullptr;
    usize n = 0;
    Aligned(const Array<u8>& a) : n(a.len) { p = (u8*)alloc_in(mem_general(), n ? n : 16, 16); KV_TEST_HAVE(p); memcpy(p, a.data, n); }
    ~Aligned() { free_in(mem_general(), p, n ? n : 16); }
};

void small_level(LokWriter& w) {
    w.init(mem_general());
    u32 kit = w.add_model("warren/kit.mok");
    w.add_model("warren/props.mok");
    LokPiece floor{};
    floor.model = kit; floor.node = 3;
    floor.translation[0] = 2; floor.rotation[3] = 1; floor.scale[0] = floor.scale[1] = floor.scale[2] = 1;
    w.pieces.push(floor);
    Static3Writer s;
    s.init(mem_general());
    u32 a = s.add_vertex(point3{0, 0, 0}), b = s.add_vertex(point3{4, 0, 0}), c = s.add_vertex(point3{4, 0, 4});
    s.add_triangle(a, c, b, 1, 7);
    s.write(w.static_block);
    s.free();
    // The level's own properties, then a door's.
    w.first_prop = w.props.len;
    w.props.push(LokProp{w.add_string("music"), (u32)LokPropType::String, w.add_string("crypt.ogg"), 0});
    w.prop_count = 1;
    LokEntity door{};
    door.name = w.add_string("door_east"); door.cls = w.add_string("door");
    door.translation[1] = 1; door.rotation[3] = 1; door.size[0] = 1; door.size[1] = 2; door.size[2] = 0.2f;
    door.first_prop = w.props.len;
    w.props.push(LokProp{w.add_string("to"), (u32)LokPropType::String, w.add_string("cellar"), 0});
    w.props.push(LokProp{w.add_string("keys"), (u32)LokPropType::Int, (u32)(i32)-2, 0});
    w.props.push(LokProp{w.add_string("speed"), (u32)LokPropType::Float, math_bits::of(1.5f), 0});
    w.props.push(LokProp{w.add_string("locked"), (u32)LokPropType::Bool, 1, 0});
    w.props.push(LokProp{w.add_string("glow"), (u32)LokPropType::Color, 0xFF8040C0u, 0});
    door.prop_count = 5;
    w.entities.push(door);
    LokLight torch{{1, 2, 3}, {1, 0.6f, 0.3f}, 40.0f, 8.0f};
    w.lights.push(torch);
    w.agent.radius = 0.4f;
}

} // namespace

void test_lok_level(kv::TestCtx& c) {
    using namespace kv;
    c.begin("lok level");
    LokWriter w;
    small_level(w);
    Array<u8> bytes;
    bytes.alloc = mem_general();
    w.write(bytes);
    KV_CHECK(c, w.add_model("warren/kit.mok") == 0 && w.models.len == 2); // the same path, the same model
    w.free();
    {
        Aligned a(bytes);
        LokView v;
        const char* why = "";
        KV_CHECK(c, lok_read(a.p, a.n, &v, &why));
        KV_CHECK(c, v.models.len == 2 && !strcmp(v.str(v.models[1]), "warren/props.mok"));
        KV_CHECK(c, v.pieces.len == 1 && v.pieces[0].node == 3 && v.pieces[0].translation[0] == 2);
        KV_CHECK(c, v.statics.triangles.len == 1 && v.statics.triangles[0].surface == 7 && v.static_size > 0);
        KV_CHECK(c, v.agent.radius == 0.4f && v.agent.height == 1.8f);
        KV_CHECK(c, v.level_props.len == 1 && !strcmp(lok_string(v, lok_prop(v, v.level_props, "music")), "crypt.ogg"));
        KV_CHECK(c, v.entities.len == 1 && !strcmp(v.str(v.entities[0].name), "door_east") && !strcmp(v.str(v.entities[0].cls), "door") && v.entities[0].size[1] == 2);
        Span<const LokProp> props = v.props_of(v.entities[0]);
        KV_CHECK(c, props.len == 5 && !strcmp(lok_string(v, lok_prop(v, props, "to")), "cellar"));
        KV_CHECK(c, lok_int(lok_prop(v, props, "keys")) == -2 && lok_float(lok_prop(v, props, "keys")) == -2.0f);
        KV_CHECK(c, lok_float(lok_prop(v, props, "speed")) == 1.5f && lok_int(lok_prop(v, props, "speed")) == 1);
        KV_CHECK(c, lok_bool(lok_prop(v, props, "locked")) && lok_color(lok_prop(v, props, "glow")) == 0xFF8040C0u);
        // Absent, or of another type: the fallback.
        KV_CHECK(c, !lok_prop(v, props, "nope") && lok_int(lok_prop(v, props, "nope"), 9) == 9 && !strcmp(lok_string(v, lok_prop(v, props, "keys"), "x"), "x"));
        KV_CHECK(c, v.lights.len == 1 && v.lights[0].candela == 40.0f && v.lights[0].range == 8.0f);
        KV_CHECK(c, !lok_read(a.p, a.n - 16, &v, &why));
        a.p[0] ^= 1;
        KV_CHECK(c, !lok_read(a.p, a.n, &v, &why));
    }
    auto refused = [&](void (*spoil)(LokWriter&)) {
        LokWriter bad;
        small_level(bad);
        spoil(bad);
        Array<u8> b;
        b.alloc = mem_general();
        bad.write(b);
        Aligned a(b);
        LokView v;
        const char* why = nullptr;
        bool ok = lok_read(a.p, a.n, &v, &why);
        b.free();
        bad.free();
        return !ok && why;
    };
    KV_CHECK(c, refused([](LokWriter& b) { b.pieces[0].model = 5; }));                 // a piece of no model
    KV_CHECK(c, refused([](LokWriter& b) { b.pieces[0].scale[1] = KV_NAN; }));         // a placement that is not a number
    KV_CHECK(c, refused([](LokWriter& b) { b.entities[0].prop_count = 99; }));         // properties past the end
    KV_CHECK(c, refused([](LokWriter& b) { b.entities[0].cls = 100000; }));            // a string past the end
    KV_CHECK(c, refused([](LokWriter& b) { b.props[1].type = 12; }));                  // a property of no type
    KV_CHECK(c, refused([](LokWriter& b) { b.props[1].value = 100000; }));             // a string value past the end
    KV_CHECK(c, refused([](LokWriter& b) { b.static_block[4] = 9; }));                 // static collision of another version
    KV_CHECK(c, refused([](LokWriter& b) { b.static_block.clear(); }));                // none at all
    KV_CHECK(c, refused([](LokWriter& b) { b.prop_count = 50; }));                     // the level's own properties past the end
    KV_CHECK(c, refused([](LokWriter& b) { b.lights[0].candela = KV_INF; }));
    bytes.free();
}
