// The level file (korvid/lok/level.h).
#include "korvid/lok/level.h"
#include <string.h>

namespace kv {

namespace {

const char* lok_fail(const char** why, const char* text) { if (why) *why = text; return nullptr; }
usize lok_align16(usize n) { return (n + 15) & ~(usize)15; }

} // namespace

bool lok_read(const u8* data, usize size, LokView* out, const char** why) {
    *out = LokView{};
    if (!data || ((usize)data & 15) != 0) return lok_fail(why, "the bytes are not 16-aligned"), false;
    if (size < sizeof(LokHeader)) return lok_fail(why, "too short for a header"), false;
    LokHeader h;
    memcpy(&h, data, sizeof h);
    if (h.magic != kLokMagic) return lok_fail(why, "not a .lok"), false;
    if (h.version != kLokVersion) return lok_fail(why, "a .lok of another version"), false;
    if (h.file_size != size) return lok_fail(why, "its size is not the header's"), false;
    if (h.sections > (u32)LokSection::Count || sizeof(LokHeader) + (usize)h.sections * sizeof(LokSectionEntry) > size)
        return lok_fail(why, "its section table runs past the file"), false;
    const LokSectionEntry* table = (const LokSectionEntry*)(data + sizeof(LokHeader));
    const void* base[(u32)LokSection::Count] = {};
    u64 bytes[(u32)LokSection::Count] = {};
    u32 counts[(u32)LokSection::Count] = {};
    for (u32 i = 0; i < h.sections; ++i) {
        const LokSectionEntry& e = table[i];
        if (e.kind == 0 || e.kind >= (u32)LokSection::Count) return lok_fail(why, "a section of an unknown kind"), false;
        if (base[e.kind]) return lok_fail(why, "a section twice"), false;
        if ((e.offset & 15) != 0 || e.offset > size || e.size > size - e.offset) return lok_fail(why, "a section runs past the file"), false;
        base[e.kind] = data + e.offset;
        bytes[e.kind] = e.size;
        counts[e.kind] = e.count;
    }
    auto items = [&](LokSection s, usize item, const void** p, u32* n) -> bool {
        u32 k = (u32)s;
        *p = base[k];
        *n = base[k] ? counts[k] : 0;
        return (u64)*n * item == (base[k] ? bytes[k] : 0);
    };
    const void* p;
    u32 n;
    LokView v;
    v.strings = (const char*)base[(u32)LokSection::Strings];
    v.strings_size = (u32)bytes[(u32)LokSection::Strings];
    if (v.strings_size && v.strings[v.strings_size - 1] != 0) return lok_fail(why, "the strings do not end"), false;
    if (!items(LokSection::Models, sizeof(u32), &p, &n)) return lok_fail(why, "the models' size"), false;
    v.models = Span<const u32>((const u32*)p, n);
    if (!items(LokSection::Pieces, sizeof(LokPiece), &p, &n)) return lok_fail(why, "the pieces' size"), false;
    v.pieces = Span<const LokPiece>((const LokPiece*)p, n);
    if (!items(LokSection::Entities, sizeof(LokEntity), &p, &n)) return lok_fail(why, "the entities' size"), false;
    v.entities = Span<const LokEntity>((const LokEntity*)p, n);
    if (!items(LokSection::Props, sizeof(LokProp), &p, &n)) return lok_fail(why, "the properties' size"), false;
    v.props = Span<const LokProp>((const LokProp*)p, n);
    if (!items(LokSection::Lights, sizeof(LokLight), &p, &n)) return lok_fail(why, "the lights' size"), false;
    v.lights = Span<const LokLight>((const LokLight*)p, n);
    v.static_bytes = (const u8*)base[(u32)LokSection::Static];
    v.static_size = bytes[(u32)LokSection::Static];
    if (!v.static_bytes) return lok_fail(why, "no static collision (an empty block is still a block)"), false;
    const char* inner = nullptr;
    if (!static3_read(v.static_bytes, (usize)v.static_size, &v.statics, &inner)) return lok_fail(why, inner ? inner : "its static collision"), false;

    auto str_ok = [&](u32 at) { return at == kLokNone || at < v.strings_size; };
    auto finite = [](const f32* f, u32 count) { bool ok = true; for (u32 i = 0; i < count; ++i) ok = ok && isfinite(f[i]); return ok; };
    for (u32 m : v.models)
        if (m >= v.strings_size) return lok_fail(why, "a model's path"), false;
    for (const LokPiece& pc : v.pieces) {
        if (pc.model >= v.models.len) return lok_fail(why, "a piece's model"), false;
        if (!finite(pc.translation, 3) || !finite(pc.rotation, 4) || !finite(pc.scale, 3)) return lok_fail(why, "a piece's placement is not finite"), false;
    }
    auto props_ok = [&](u32 first, u32 count) { return first <= v.props.len && count <= v.props.len - first; };
    for (const LokEntity& e : v.entities) {
        if (!str_ok(e.name) || e.cls >= v.strings_size) return lok_fail(why, "an entity's strings"), false;
        if (!props_ok(e.first_prop, e.prop_count)) return lok_fail(why, "an entity's properties"), false;
        if (!finite(e.translation, 3) || !finite(e.rotation, 4) || !finite(e.size, 3)) return lok_fail(why, "an entity's placement is not finite"), false;
    }
    for (const LokProp& pr : v.props) {
        if (pr.key >= v.strings_size || pr.type > (u32)LokPropType::Color) return lok_fail(why, "a property's key or type"), false;
        if (pr.type == (u32)LokPropType::String && pr.value >= v.strings_size) return lok_fail(why, "a property's string"), false;
    }
    for (const LokLight& l : v.lights)
        if (!finite(l.position, 3) || !finite(l.color, 3) || !isfinite(l.candela) || !isfinite(l.range)) return lok_fail(why, "a light is not finite"), false;
    if (!props_ok(h.first_prop, h.prop_count)) return lok_fail(why, "the level's properties"), false;
    if (!isfinite(h.agent.radius) || !isfinite(h.agent.height) || !isfinite(h.agent.step_height) || !isfinite(h.agent.slope_limit)) return lok_fail(why, "the agent is not finite"), false;
    v.agent = h.agent;
    v.level_props = Span<const LokProp>(v.props.data + h.first_prop, h.prop_count);
    *out = v;
    return true;
}

const LokProp* lok_prop(const LokView& v, Span<const LokProp> props, const char* key) {
    for (const LokProp& p : props)
        if (!strcmp(v.str(p.key), key)) return &p;
    return nullptr;
}

const char* lok_string(const LokView& v, const LokProp* p, const char* fallback) {
    return p && p->type == (u32)LokPropType::String ? v.str(p->value) : fallback;
}
i32 lok_int(const LokProp* p, i32 fallback) {
    if (!p) return fallback;
    if (p->type == (u32)LokPropType::Int || p->type == (u32)LokPropType::Bool) return (i32)p->value;
    if (p->type == (u32)LokPropType::Float) return (i32)math_bits::f32_of(p->value);
    return fallback;
}
f32 lok_float(const LokProp* p, f32 fallback) {
    if (!p) return fallback;
    if (p->type == (u32)LokPropType::Float) return math_bits::f32_of(p->value);
    if (p->type == (u32)LokPropType::Int) return (f32)(i32)p->value;
    return fallback;
}
bool lok_bool(const LokProp* p, bool fallback) { return p && p->type == (u32)LokPropType::Bool ? p->value != 0 : fallback; }
u32  lok_color(const LokProp* p, u32 fallback) { return p && p->type == (u32)LokPropType::Color ? p->value : fallback; }

void LokWriter::init(Allocator* a) {
    strings.alloc = a; models.alloc = a; pieces.alloc = a; static_block.alloc = a; entities.alloc = a; props.alloc = a; lights.alloc = a;
}
void LokWriter::free() {
    strings.free(); models.free(); pieces.free(); static_block.free(); entities.free(); props.free(); lights.free();
}
u32 LokWriter::add_string(const char* s) {
    if (!s) return kLokNone;
    u32 at = strings.len;
    usize n = strlen(s) + 1;
    memcpy(strings.push_n((u32)n), s, n);
    return at;
}
u32 LokWriter::add_model(const char* asset_path) {
    for (u32 i = 0; i < models.len; ++i)
        if (!strcmp(strings.data + models[i], asset_path)) return i;
    models.push(add_string(asset_path));
    return models.len - 1;
}

void LokWriter::write(Array<u8>& out) const {
    struct Part { LokSection kind; u32 count; const void* data; u64 size; };
    const Part parts[] = {
        {LokSection::Strings, strings.len, strings.data, strings.len},
        {LokSection::Models, models.len, models.data, (u64)models.len * sizeof(u32)},
        {LokSection::Pieces, pieces.len, pieces.data, (u64)pieces.len * sizeof(LokPiece)},
        {LokSection::Static, static_block.len, static_block.data, static_block.len},
        {LokSection::Entities, entities.len, entities.data, (u64)entities.len * sizeof(LokEntity)},
        {LokSection::Props, props.len, props.data, (u64)props.len * sizeof(LokProp)},
        {LokSection::Lights, lights.len, lights.data, (u64)lights.len * sizeof(LokLight)},
    };
    const u32 n = (u32)(sizeof parts / sizeof parts[0]);
    usize at = lok_align16(sizeof(LokHeader) + n * sizeof(LokSectionEntry));
    LokSectionEntry table[n];
    for (u32 i = 0; i < n; ++i) {
        table[i] = LokSectionEntry{(u32)parts[i].kind, parts[i].count, (u64)at, parts[i].size, 0};
        at = lok_align16(at + (usize)parts[i].size);
    }
    LokHeader h{kLokMagic, kLokVersion, n, 0, (u64)at, agent, first_prop, prop_count};
    u8* dst = out.push_n((u32)at);
    memset(dst, 0, at);
    memcpy(dst, &h, sizeof h);
    memcpy(dst + sizeof h, table, sizeof table);
    for (u32 i = 0; i < n; ++i)
        if (parts[i].size) memcpy(dst + table[i].offset, parts[i].data, (usize)parts[i].size);
}

} // namespace kv
