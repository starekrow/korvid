// goldberg's reader of Effekseer's compiled effects (efk_read.h). Each function names the
// EffekseerForCpp 1.80.8 function it follows; the version gates are the runtime's. Blocks
// only a version past 1800 has (collisions, the 1802 CommonValues layout, the UV flip
// probability, a model spawn's coordinate space) are named where they would be and not
// read, since efk_read refuses those versions.
#include "efk_read.h"
#include "korvid/core/format.h"
#include <stdarg.h>
#include <string.h>

namespace kv {

namespace {

// The runtime's version constants (Utils/Effekseer.BinaryVersion.h).
constexpr i32 kEfkV15 = 1500;
constexpr i32 kEfkV16A1 = 1600;
constexpr i32 kEfkV16A2 = 1601;
constexpr i32 kEfkV16A3 = 1602;
constexpr i32 kEfkV16A4 = 1603;
constexpr i32 kEfkV16A5 = 1604;
constexpr i32 kEfkV16A6 = 1605;
constexpr i32 kEfkV16A7 = 1606;
constexpr i32 kEfkV16A8 = 1607;
constexpr i32 kEfkV16A9 = 1608;
constexpr i32 kEfkV17A1 = 1700;
constexpr i32 kEfkV17A3 = 1702;
constexpr i32 kEfkV17A4 = 1703;
constexpr i32 kEfkV17A5 = 1704;
constexpr i32 kEfkV18A1 = 1800;

constexpr i32 kEfkElementCountMax = 1024;    // LoadBody's elementCountMax
constexpr i32 kEfkDynamicBinaryMax = 102400; // LoadBody's dynamicBinaryCountMax
constexpr u32 kEfkDepthMax = 255;            // EffectNodeImplemented::Create's generation limit

// The read position, where errors go, and which node and block it is in.
struct EfkR {
    const u8*  data = nullptr;
    usize      size = 0;
    usize      off = 0;
    i32        v = 0;
    bool       samples18 = false; // read 1800 as the samples are laid out (see efk_read)
    bool       sized = false;     // reading inside a size-prefixed block, which ends at `size`
    EfkEffect* fx = nullptr;
    char*      err = nullptr;
    usize      err_cap = 0;
    const char* block = "header";
    u32        path[kEfkDepthMax + 2] = {};
    u32        depth = 0; // 0: not in a node; 1: the root; n: path[1, n) are the indexes below it
};

// "node 0/2/1: rotation: <why>", or "header: <why>".
bool efk_fail(EfkR& r, const char* fmt, ...) KV_PRINTF(2, 3);
bool efk_fail(EfkR& r, const char* fmt, ...) {
    if (!r.err || r.err_cap == 0) return false;
    char where[600];
    if (r.depth == 0) {
        format(where, sizeof where, "%s", r.block);
    } else if (r.depth == 1) {
        format(where, sizeof where, "root node: %s", r.block);
    } else {
        usize n = (usize)format(where, sizeof where, "node ");
        for (u32 i = 1; i < r.depth && n < sizeof where; i++) {
            i32 w = format(where + n, sizeof where - n, i > 1 ? "/%u" : "%u", r.path[i]);
            if (w < 0) break;
            n += (usize)w;
        }
        if (n < sizeof where) format(where + n, sizeof where - n, ": %s", r.block);
    }
    char why[300];
    va_list ap;
    va_start(ap, fmt);
    vformat(why, sizeof why, fmt, ap);
    va_end(ap);
    format(r.err, r.err_cap, "%s: %s", where, why);
    return false;
}

bool efk_need(EfkR& r, usize n) {
    if (r.off <= r.size && n <= r.size - r.off) return true;
    usize have = r.off <= r.size ? r.size - r.off : 0;
    return efk_fail(r, "the %s ends at byte %zu, %zu bytes short", r.sized ? "block" : "data", r.size, n - have);
}

bool efk_bytes(EfkR& r, void* out, usize n) {
    if (!efk_need(r, n)) return false;
    if (n) memcpy(out, r.data + r.off, n);
    r.off += n;
    return true;
}
bool efk_skip(EfkR& r, usize n) {
    if (!efk_need(r, n)) return false;
    r.off += n;
    return true;
}
bool efk_i32(EfkR& r, i32* v) { return efk_bytes(r, v, 4); }
bool efk_f32(EfkR& r, f32* v) { return efk_bytes(r, v, 4); }
bool efk_u8(EfkR& r, u8* v) { return efk_bytes(r, v, 1); }
bool efk_f32s(EfkR& r, f32* v, u32 n) { return efk_bytes(r, v, (usize)n * 4); }
bool efk_rgba(EfkR& r, EfkRgba* c) {
    u8 b[4];
    if (!efk_bytes(r, b, 4)) return false;
    c->r = b[0], c->g = b[1], c->b = b[2], c->a = b[3];
    return true;
}
bool efk_randf(EfkR& r, EfkRandF* v) { return efk_f32(r, &v->max) && efk_f32(r, &v->min); }
bool efk_randi(EfkR& r, EfkRandI* v) { return efk_i32(r, &v->max) && efk_i32(r, &v->min); }
bool efk_randv3(EfkR& r, EfkRandV3* v) { return efk_f32s(r, v->max, 3) && efk_f32s(r, v->min, 3); }

// An i32 in [lo, hi], or a failure naming `what`.
bool efk_i32_in(EfkR& r, i32* v, i32 lo, i32 hi, const char* what) {
    if (!efk_i32(r, v)) return false;
    if (*v < lo || *v > hi) return efk_fail(r, "%s %d is outside %d..%d", what, *v, lo, hi);
    return true;
}
bool efk_unknown(EfkR& r, const char* what, i32 v) { return efk_fail(r, "unknown %s %d", what, v); }

// A size-prefixed block's size, as the loaders check it: exactly `expect`.
bool efk_size_is(EfkR& r, i32 expect) {
    i32 size = 0;
    if (!efk_i32(r, &size)) return false;
    if (size != expect) return efk_fail(r, "its size is %d, not %d", size, expect);
    return true;
}

// A RefMinMax pair (two equation indexes, max then min): notes a used equation.
bool efk_ref_pair(EfkR& r, bool* uses) {
    i32 ref[2];
    if (!efk_i32(r, &ref[0]) || !efk_i32(r, &ref[1])) return false;
    if (ref[0] >= 0 || ref[1] >= 0) *uses = true;
    return true;
}
bool efk_ref_one(EfkR& r, bool* uses) {
    i32 ref = 0;
    if (!efk_i32(r, &ref)) return false;
    if (ref >= 0) *uses = true;
    return true;
}

// ---- F-curves (Effekseer.FCurves.cpp) -------------------------------------------------

// FCurve::Load.
bool efk_fcurve(EfkR& r, EfkFCurve* c) {
    i32 count = 0;
    if (!efk_i32(r, &c->start_edge) || !efk_i32(r, &c->end_edge) || !efk_f32(r, &c->offset_max) ||
        !efk_f32(r, &c->offset_min) || !efk_i32(r, &c->offset) || !efk_i32(r, &c->length) ||
        !efk_i32(r, &c->freq) || !efk_i32(r, &count))
        return false;
    if (count < 0 || count > 65536) return efk_fail(r, "an F-curve's key count %d is outside 0..65536", count);
    if (count > 0 && c->freq <= 0) return efk_fail(r, "an F-curve's key spacing is %d", c->freq);
    if (!efk_need(r, (usize)count * 4)) return false;
    c->first_key = r.fx->keys.len;
    c->key_count = (u32)count;
    f32* k = r.fx->keys.push_n((u32)count);
    return efk_f32s(r, k, (u32)count);
}

// FCurveScalar, FCurveVector2D, FCurveVector3D, FCurveVectorColor::Load: the timeline (from
// `timeline_from`), then `n` curves.
bool efk_fcurves(EfkR& r, u32 n, i32 timeline_from, i32* timeline, EfkFCurve* keep) {
    i32 tl = 0;
    if (r.v >= timeline_from && !efk_i32(r, &tl)) return false;
    if (timeline) *timeline = tl;
    for (u32 i = 0; i < n; i++) {
        EfkFCurve c;
        if (!efk_fcurve(r, &c)) return false;
        if (keep) keep[i] = c;
    }
    return true;
}
bool efk_fcurve_v2(EfkR& r) { return efk_fcurves(r, 2, 15, nullptr, nullptr); }
bool efk_fcurve_v3(EfkR& r) { return efk_fcurves(r, 3, 15, nullptr, nullptr); }
bool efk_fcurve_scalar(EfkR& r) { return efk_fcurves(r, 1, kEfkV16A1, nullptr, nullptr); }

// ---- easings (Parameter/Effekseer.Easing.h) -------------------------------------------

// ParameterEasing<T>::Load, over a block of `size` bytes from the read position, which it
// does not move: the caller skips the block. `elems` is 1 (a float) or 3 (a vector);
// `dyn_from` and `append_from` the parameter's minDynamicParameterVersion_ and
// minAppendParameterVersion_.
bool efk_easing(EfkR& r, i32 size, u32 elems, i32 dyn_from, i32 append_from, bool* uses,
                EfkRandV3* start3, EfkRandV3* end3, EfkRandV3* mid3, EfkRandF* start1, EfkRandF* end1,
                EfkRandF* mid1, bool* has_middle, i32* kind, f32* speed, i32* channels, bool* individual,
                i32* kinds) {
    if (size < 0 || !efk_need(r, (usize)size)) return false;
    EfkR s = r;
    s.size = r.off + (usize)size;
    s.sized = true;
    auto value = [&](EfkRandV3* v3, EfkRandF* v1) {
        if (elems == 3) {
            EfkRandV3 t;
            if (!efk_randv3(s, &t)) return false;
            if (v3) *v3 = t;
        } else {
            EfkRandF t;
            if (!efk_randf(s, &t)) return false;
            if (v1) *v1 = t;
        }
        return true;
    };
    if (r.v >= dyn_from && (!efk_ref_pair(s, uses) || !efk_ref_pair(s, uses))) return false;
    if (!value(start3, start1) || !value(end3, end1)) return false;
    *kind = 0;
    if (r.v >= append_from) {
        i32 middle = 0;
        if (!efk_i32(s, &middle)) return false;
        *has_middle = middle > 0;
        if (*has_middle && (!efk_ref_pair(s, uses) || !value(mid3, mid1))) return false;
        if (!efk_i32(s, kind)) return false;
        if (*kind == 0 && !efk_f32s(s, speed, 3)) return false;
        i32 channel = 0;
        if (!efk_i32(s, &channel)) return false;
        if (channels) *channels = channel;
        i32 indiv = 0;
        if (!efk_i32(s, &indiv)) return false;
        if (individual) *individual = indiv > 0;
        if (indiv > 0) {
            for (u32 i = 0; i < elems; i++) {
                i32 k = 0;
                if (!efk_i32(s, &k)) return false;
                if (kinds) kinds[i] = k;
            }
        }
    } else {
        if (!efk_f32s(s, speed, 3)) return false;
    }
    return true;
}

// ParameterEasingSIMDVec3::Load (its versions are the defaults, 14 and 1600).
bool efk_easing_v3(EfkR& r, i32 size, EfkEasingV3* e, bool* uses) {
    return efk_easing(r, size, 3, 14, kEfkV16A1, uses, &e->start, &e->end, &e->middle, nullptr, nullptr,
                      nullptr, &e->has_middle, &e->kind, e->speed, &e->channels, &e->individual, e->kinds);
}
// ParameterEasingFloat::Load, with its two versions.
bool efk_easing_f(EfkR& r, i32 size, i32 from, EfkEasingF* e, bool* uses) {
    return efk_easing(r, size, 1, from, from, uses, nullptr, nullptr, nullptr, &e->start, &e->end, &e->middle,
                      &e->has_middle, &e->kind, e->speed, nullptr, nullptr, nullptr);
}
// LoadFloatEasing (Utils/Effekseer.Compatiblity.h), for a ParameterEasingFloat{1608, 1608},
// read as version `v`: sized from 1608, before it the 28 bytes of an easing_float.
bool efk_float_easing(EfkR& r, i32 v, EfkEasingF* e, bool* uses) {
    EfkR rv = r;
    rv.v = v;
    i32 size = 28;
    if (v >= kEfkV16A9 && !efk_i32(rv, &size)) return false;
    if (!efk_easing_f(rv, size, kEfkV16A9, e, uses)) return false;
    if (!efk_skip(rv, (usize)size)) return false;
    r.off = rv.off;
    return true;
}

// ---- colors and gradients -------------------------------------------------------------

// random_color::load.
bool efk_rand_color(EfkR& r, EfkRandColor* c) {
    if (r.v >= 4) {
        if (!efk_u8(r, &c->mode) || !efk_skip(r, 1)) return false;
    }
    return efk_rgba(r, &c->max) && efk_rgba(r, &c->min);
}

// LoadGradient (Parameter/Effekseer.Parameters.cpp).
bool efk_gradient(EfkR& r, EfkGradient* g) {
    if (!efk_i32_in(r, &g->color_count, 0, 8, "a gradient's color key count")) return false;
    for (i32 i = 0; i < g->color_count; i++) {
        EfkGradient::ColorKey& k = g->colors[i];
        if (!efk_f32(r, &k.position) || !efk_f32s(r, k.rgb, 3) || !efk_f32(r, &k.intensity)) return false;
    }
    if (!efk_i32_in(r, &g->alpha_count, 0, 8, "a gradient's alpha key count")) return false;
    for (i32 i = 0; i < g->alpha_count; i++) {
        if (!efk_f32(r, &g->alphas[i].position) || !efk_f32(r, &g->alphas[i].alpha)) return false;
    }
    return true;
}

// AllTypeColorParameter::load.
bool efk_color(EfkR& r, EfkColor* c) {
    if (!efk_i32(r, &c->type)) return false;
    switch (c->type) {
    case 0: return efk_rgba(r, &c->fixed);
    case 1: return efk_rand_color(r, &c->random);
    case 2:
        return efk_rand_color(r, &c->easing.start) && efk_rand_color(r, &c->easing.end) &&
               efk_f32s(r, c->easing.speed, 3);
    case 3: return efk_fcurves(r, 4, 15, &c->fcurve_timeline, c->fcurve);
    case 4: return efk_gradient(r, &c->gradient);
    default: return efk_unknown(r, "color type", c->type);
    }
}

// ---- the effect's header (EffectImplemented::LoadBody) --------------------------------

// A UTF-16 path of `length` units, kept as UTF-8 in fx->text when `keep`.
bool efk_path(EfkR& r, bool keep) {
    i32 length = 0;
    if (!efk_i32_in(r, &length, 0, kEfkElementCountMax, "a path's length")) return false;
    if (!efk_need(r, (usize)length * 2)) return false;
    const u8* p = r.data + r.off;
    r.off += (usize)length * 2;
    if (!keep) return true;
    r.fx->color_textures.push(r.fx->text.len);
    for (i32 i = 0; i < length; i++) {
        u32 c = (u32)p[i * 2] | ((u32)p[i * 2 + 1] << 8);
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < length) {
            u32 lo = (u32)p[i * 2 + 2] | ((u32)p[i * 2 + 3] << 8);
            if (lo >= 0xDC00 && lo < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        if (c >= 0xD800 && c < 0xE000) c = 0xFFFD; // an unpaired surrogate
        char u[4];
        u32 n = 0;
        if (c < 0x80) {
            u[n++] = (char)c;
        } else if (c < 0x800) {
            u[n++] = (char)(0xC0 | (c >> 6));
            u[n++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            u[n++] = (char)(0xE0 | (c >> 12));
            u[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            u[n++] = (char)(0x80 | (c & 0x3F));
        } else {
            u[n++] = (char)(0xF0 | (c >> 18));
            u[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
            u[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            u[n++] = (char)(0x80 | (c & 0x3F));
        }
        for (u32 k = 0; k < n; k++) r.fx->text.push(u[k]);
    }
    r.fx->text.push('\0');
    return true;
}

// A list of paths: a count in 0..1024, then each path.
bool efk_paths(EfkR& r, const char* what, bool keep, u32* count) {
    r.block = what;
    i32 n = 0;
    if (!efk_i32_in(r, &n, 0, kEfkElementCountMax, "the count")) return false;
    *count = (u32)n;
    for (i32 i = 0; i < n; i++) {
        if (!efk_path(r, keep)) return false;
    }
    return true;
}

// ProceduralModelParameter::Load.
bool efk_procedural_model(EfkR& r) {
    i32 type = 0, primitive = 0;
    if (!efk_i32(r, &type)) return false;
    if (type == 0) { // mesh: angle begin and end, divisions, then the rotation
        if (!efk_skip(r, 16)) return false;
        if (r.v >= kEfkV16A9 && !efk_skip(r, 4)) return false;
    } else if (type == 1) { // ribbon: cross section, rotation, vertices, sizes, angles, noises, count
        if (!efk_skip(r, 4 + 4 + 4 + 8 + 8 + 8 + 4)) return false;
    } else {
        return efk_unknown(r, "procedural model type", type);
    }
    if (!efk_i32(r, &primitive)) return false;
    static const u32 primitive_bytes[] = {12, 8, 12, 32}; // sphere, cone, cylinder, spline4
    if (primitive < 0 || primitive > 3) return efk_unknown(r, "procedural model primitive", primitive);
    if (!efk_skip(r, primitive_bytes[primitive])) return false;
    // The axis; tilt noise (3 pairs); wave and curl noise (3 triples each); six colors.
    if (!efk_skip(r, 4 + 24 + 36 + 36 + 24)) return false;
    if (r.v >= kEfkV16A9 && !efk_skip(r, 12 + 8)) return false; // three more colors, the color center
    if (!efk_skip(r, 8)) return false;                          // the color center's area
    if (r.v >= kEfkV16A9 && !efk_skip(r, 36 + 16)) return false; // vertex color noise, UV position and size
    return true;
}

// ---- a node's blocks (EffectNodeImplemented::LoadParameter and what it calls) ---------

// ParameterCommonValues::Load, the 14 to 1801 layout (ParameterCommonValues_BackCompatibility_17).
bool efk_common(EfkR& r, EfkNode* n) {
    r.block = "common values";
    i32 size = 0;
    if (!efk_i32_in(r, &size, 0, 64 * 1024, "its size")) return false;
    if (size != 80) return efk_fail(r, "its size is %d, not 80", size);
    EfkCommon& c = n->common;
    i32 ref_max_gen = 0, remove[3] = {};
    if (!efk_i32(r, &ref_max_gen)) return false;
    if (ref_max_gen >= 0) n->uses_equations = true;
    for (u32 i = 0; i < 3; i++) {
        if (!efk_ref_pair(r, &n->uses_equations)) return false;
    }
    if (!efk_i32(r, &c.max_generation)) return false;
    if (!efk_i32_in(r, &c.translation_bind, 0, 5, "translation bind type") ||
        !efk_i32_in(r, &c.rotation_bind, 0, 3, "rotation bind type") ||
        !efk_i32_in(r, &c.scaling_bind, 0, 3, "scaling bind type"))
        return false;
    if (!efk_i32(r, &remove[0]) || !efk_i32(r, &remove[1]) || !efk_i32(r, &remove[2])) return false;
    if (!efk_randi(r, &c.life) || !efk_randf(r, &c.generation_time) || !efk_randf(r, &c.generation_offset))
        return false;
    c.infinite = c.max_generation > 0x7FFFFFFF / 2;
    c.remove_when_life_ends = remove[0] > 0;
    c.remove_when_parent_removed = remove[1] > 0;
    c.remove_when_children_gone = remove[2] > 0;
    return true;
}

// TriggerParameter::Load: from 1700, a flag byte and a 2-byte trigger for each flag set.
bool efk_trigger(EfkR& r) {
    r.block = "triggers";
    if (r.v < kEfkV17A1) return true;
    u8 flags = 0;
    if (!efk_u8(r, &flags)) return false;
    for (u32 i = 0; i < 3; i++) {
        if ((flags & (1u << i)) && !efk_skip(r, 2)) return false;
    }
    return true;
}

// TranslationParameter::Load.
bool efk_translation(EfkR& r, EfkNode* n) {
    r.block = "translation";
    EfkTranslation& t = n->translation;
    i32 type = 0;
    if (!efk_i32(r, &type)) return false;
    t.type = (EfkTranslationType)type;
    i32 size = 0;
    switch (t.type) {
    case EfkTranslationType::Fixed: // ParameterTranslationFixed: an equation, the position
        if (!efk_size_is(r, 16) || !efk_ref_one(r, &n->uses_equations)) return false;
        return efk_f32s(r, t.fixed, 3);
    case EfkTranslationType::Pva: // ParameterTranslationPVA: three equation pairs, then P, V, A
        if (!efk_size_is(r, 96)) return false;
        for (u32 i = 0; i < 3; i++) {
            if (!efk_ref_pair(r, &n->uses_equations)) return false;
        }
        return efk_randv3(r, &t.pva.p) && efk_randv3(r, &t.pva.v) && efk_randv3(r, &t.pva.a);
    case EfkTranslationType::Easing:
        if (!efk_i32_in(r, &size, 0, 64 * 1024, "its size")) return false;
        return efk_easing_v3(r, size, &t.easing, &n->uses_equations) && efk_skip(r, (usize)size);
    case EfkTranslationType::FCurve: // the size is read and not used: the curves say theirs
        if (!efk_i32_in(r, &size, 0, 1024 * 1024, "its size")) return false;
        return efk_fcurve_v3(r);
    case EfkTranslationType::NurbsCurve: return efk_skip(r, 16); // index, scale, speed, loop type
    case EfkTranslationType::ViewOffset: return efk_skip(r, 8);  // a random distance
    case EfkTranslationType::None: return true;
    default: return efk_unknown(r, "translation type", type);
    }
}

// LocalForceFieldElementParameter::Load.
bool efk_force_field(EfkR& r, EfkNode* n) {
    i32 type = 0;
    if (!efk_i32(r, &type)) return false;
    if (r.v >= kEfkV16A1 && !efk_skip(r, 4 + 12 + 12)) return false; // power, position, rotation
    bool known = true;
    switch (type) {
    case 2: // force: gravitation
        if (!efk_skip(r, 4)) return false;
        break;
    case 3: break; // wind
    case 4:        // vortex: its type, from 1601
        if (r.v >= kEfkV16A2 && !efk_skip(r, 4)) return false;
        break;
    case 1: // turbulence: its type (1601), seed, scale, strength (before 1601), octave
        if (r.v >= kEfkV16A2 && !efk_skip(r, 4)) return false;
        if (!efk_skip(r, 8)) return false;
        if (r.v < kEfkV16A2 && !efk_skip(r, 4)) return false;
        if (!efk_skip(r, 4)) return false;
        break;
    case 7: break;                               // drag
    case 8: if (!efk_skip(r, 12)) return false; break; // gravity
    case 9: if (!efk_skip(r, 12)) return false; break; // attraction: control, min and max range
    default: known = false; break;               // the runtime takes it as no field
    }
    if (known) {
        n->force_fields = true;
        n->force_field_kinds |= 1u << type;
    }
    if (r.v >= kEfkV16A1) {
        i32 falloff = 0;
        if (!efk_i32(r, &falloff)) return false;
        if (falloff < 0 || falloff > 3) return efk_unknown(r, "force field falloff", falloff);
        if (falloff != 0 && !efk_skip(r, 12)) return false; // power, max and min distance
        if (falloff >= 2 && !efk_skip(r, 12)) return false; // tube: radii; cone: angles
    }
    return true;
}

// LocalForceFieldParameter::Load, with 1500's location abs after it (to 1600).
bool efk_force_fields(EfkR& r, EfkNode* n) {
    r.block = "local force fields";
    if (r.v >= kEfkV15) {
        i32 count = 0;
        if (!efk_i32_in(r, &count, 0, 4, "the count")) return false;
        for (i32 i = 0; i < count; i++) {
            if (!efk_force_field(r, n)) return false;
        }
    }
    if (r.v <= kEfkV16A1) {
        r.block = "location abs";
        i32 type = 0;
        if (!efk_i32(r, &type)) return false;
        static const i32 sizes[] = {0, 12, 16}; // none, gravity, attraction
        if (type < 0 || type > 2) return efk_unknown(r, "location abs type", type);
        if (!efk_size_is(r, sizes[type]) || !efk_skip(r, (usize)sizes[type])) return false;
        if (type == 1) n->force_fields = true, n->force_field_kinds |= 1u << 8;
        if (type == 2) n->force_fields = true, n->force_field_kinds |= 1u << 9;
    }
    return true;
}

// RotationParameter::Load.
bool efk_rotation(EfkR& r, EfkNode* n) {
    r.block = "rotation";
    EfkRotation& t = n->rotation;
    i32 type = 0, size = 0;
    if (!efk_i32(r, &type)) return false;
    t.type = (EfkRotationType)type;
    switch (t.type) {
    case EfkRotationType::Fixed:
        if (!efk_size_is(r, 16) || !efk_ref_one(r, &n->uses_equations)) return false;
        return efk_f32s(r, t.fixed, 3);
    case EfkRotationType::Pva:
        if (!efk_size_is(r, 96)) return false;
        for (u32 i = 0; i < 3; i++) {
            if (!efk_ref_pair(r, &n->uses_equations)) return false;
        }
        return efk_randv3(r, &t.pva.p) && efk_randv3(r, &t.pva.v) && efk_randv3(r, &t.pva.a);
    case EfkRotationType::Easing:
        if (!efk_i32_in(r, &size, 0, 64 * 1024, "its size")) return false;
        return efk_easing_v3(r, size, &t.easing, &n->uses_equations) && efk_skip(r, (usize)size);
    case EfkRotationType::AxisPva: // the axis, then rotation, velocity, acceleration
        return efk_size_is(r, 48) && efk_skip(r, 48);
    case EfkRotationType::AxisEasing: {
        EfkEasingF e;
        if (!efk_i32_in(r, &size, 0, 1024 * 1024, "its size")) return false;
        return efk_skip(r, 24) && efk_float_easing(r, r.v, &e, &n->uses_equations);
    }
    case EfkRotationType::FCurve:
        if (!efk_i32_in(r, &size, 0, 1024 * 1024, "its size")) return false;
        return efk_fcurve_v3(r);
    case EfkRotationType::RotateToViewpoint:
        return efk_i32_in(r, &size, 0, 64 * 1024, "its size");
    case EfkRotationType::Velocity: // the runtime reads the axis and steps 4 bytes, whatever the size
        return efk_i32_in(r, &size, 4, 64 * 1024, "its size") && efk_skip(r, 4);
    case EfkRotationType::None: return true;
    default: return efk_unknown(r, "rotation type", type);
    }
}

// ScalingParameter::Load.
bool efk_scaling(EfkR& r, EfkNode* n) {
    r.block = "scaling";
    EfkScaling& t = n->scaling;
    i32 type = 0, size = 0;
    if (!efk_i32(r, &type)) return false;
    t.type = (EfkScalingType)type;
    switch (t.type) {
    case EfkScalingType::Fixed:
        if (!efk_size_is(r, 16) || !efk_ref_one(r, &n->uses_equations)) return false;
        return efk_f32s(r, t.fixed, 3);
    case EfkScalingType::Pva:
        if (!efk_size_is(r, 96)) return false;
        for (u32 i = 0; i < 3; i++) {
            if (!efk_ref_pair(r, &n->uses_equations)) return false;
        }
        return efk_randv3(r, &t.pva.p) && efk_randv3(r, &t.pva.v) && efk_randv3(r, &t.pva.a);
    case EfkScalingType::Easing:
        if (!efk_i32_in(r, &size, 0, 64 * 1024, "its size")) return false;
        return efk_easing_v3(r, size, &t.easing, &n->uses_equations) && efk_skip(r, (usize)size);
    case EfkScalingType::SinglePva:
        return efk_size_is(r, 24) && efk_randf(r, &t.single_pva[0]) && efk_randf(r, &t.single_pva[1]) &&
               efk_randf(r, &t.single_pva[2]);
    case EfkScalingType::SingleEasing:
        if (!efk_i32_in(r, &size, 0, 64 * 1024, "its size")) return false;
        return efk_easing_f(r, size, kEfkV16A9, &t.single_easing, &n->uses_equations) && efk_skip(r, (usize)size);
    case EfkScalingType::FCurve:
        if (!efk_i32_in(r, &size, 0, 1024 * 1024, "its size")) return false;
        return efk_fcurve_v3(r);
    case EfkScalingType::SingleFCurve:
        if (!efk_i32_in(r, &size, 0, 1024 * 1024, "its size")) return false;
        return efk_fcurve_scalar(r);
    case EfkScalingType::None: return true;
    default: return efk_unknown(r, "scaling type", type);
    }
}

// ParameterGenerationLocation::load.
bool efk_spawn(EfkR& r, EfkNode* n) {
    r.block = "generation location";
    EfkSpawn& s = n->spawn;
    i32 rotates = 0, type = 0;
    if (!efk_i32(r, &rotates) || !efk_i32(r, &type)) return false;
    s.rotates = rotates != 0;
    s.type = (EfkSpawnType)type;
    switch (s.type) {
    case EfkSpawnType::Point: return efk_randv3(r, &s.point);
    case EfkSpawnType::Sphere:
        return efk_randf(r, &s.sphere.radius) && efk_randf(r, &s.sphere.rotation_x) &&
               efk_randf(r, &s.sphere.rotation_y);
    case EfkSpawnType::Model:
        if (r.v >= kEfkV16A3 && !efk_i32(r, &s.model.reference)) return false;
        return efk_i32(r, &s.model.index) && efk_i32(r, &s.model.kind);
        // 1802: the coordinate space, not read.
    case EfkSpawnType::Circle:
        if (!efk_i32(r, &s.circle.division) || !efk_randf(r, &s.circle.radius) ||
            !efk_randf(r, &s.circle.angle_start) || !efk_randf(r, &s.circle.angle_end) || !efk_i32(r, &s.circle.order))
            return false;
        if (r.v < 10) return true;
        return efk_i32(r, &s.circle.axis) && efk_randf(r, &s.circle.angle_noise);
    case EfkSpawnType::Line:
        return efk_i32(r, &s.line.division) && efk_randv3(r, &s.line.start) && efk_randv3(r, &s.line.end) &&
               efk_randf(r, &s.line.noise) && efk_i32(r, &s.line.order);
    default: return efk_unknown(r, "generation location type", type);
    }
}

// ParameterDepthValues::Load.
bool efk_depth(EfkR& r, EfkNode* n) {
    r.block = "depth";
    if (r.v < 12) return true;
    if (!efk_f32(r, &n->depth_offset) || !efk_skip(r, 8)) return false; // the two "scaled with" flags
    if (r.v >= 15 && !efk_skip(r, 8)) return false; // suppression of scaling by depth, depth clipping
    if (r.v >= 13 && (!efk_i32(r, &n->zsort) || !efk_i32(r, &n->drawing_priority))) return false;
    return efk_f32(r, &n->soft_particle);
}

// KillRulesParameter::Load, from 1704.
bool efk_kill_rules(EfkR& r, EfkNode* n) {
    r.block = "kill rules";
    if (r.v < kEfkV17A5) return true;
    if (!efk_i32(r, &n->kill_rule) || !efk_skip(r, 4)) return false; // the type, scale-and-rotation flag
    switch (n->kill_rule) {
    case 0: return true;
    case 1: return efk_skip(r, 12 + 12 + 4); // box: center, size, kill inside
    case 2: return efk_skip(r, 12 + 4);      // plane: axis, offset
    case 3: return efk_skip(r, 12 + 4 + 4);  // sphere: center, radius, kill inside
    default: return efk_unknown(r, "kill rule", n->kill_rule);
    }
}

// UVParameter::Load, for UV parameter `index`.
bool efk_uv(EfkR& r, u32 index, EfkUv* uv) {
    EfkUv tmp;
    EfkUv& u = uv ? *uv : tmp;
    if (!efk_i32(r, &u.type)) return false;
    switch (u.type) {
    case 0: return true;
    case 1: return efk_f32s(r, u.rect, 4);
    case 2:
        if (!efk_f32s(r, u.rect, 4) || !efk_i32(r, &u.frame_length) || !efk_i32(r, &u.frames_x) ||
            !efk_i32(r, &u.frames_y) || !efk_i32(r, &u.loop) || !efk_randi(r, &u.start_frame))
            return false;
        if (r.v >= kEfkV16A1 && index == 0) return efk_i32(r, &u.interpolation);
        return true;
    case 3: return efk_skip(r, 48); // position, size, speed: random 2D vectors
    case 4: return efk_fcurve_v2(r) && efk_fcurve_v2(r);
    default: return efk_unknown(r, "UV type", u.type);
    }
}

// ParameterCustomData::load.
bool efk_custom_data(EfkR& r, i32* type) {
    if (!efk_i32(r, type)) return false;
    switch (*type) {
    case 0: return true;
    case 20: return efk_skip(r, 8);  // fixed 2D
    case 21: return efk_skip(r, 16); // random 2D
    case 22: return efk_skip(r, 44); // easing 2D
    case 23: return efk_fcurve_v2(r);
    case 40: return efk_skip(r, 16); // fixed 4D
    case 53: return efk_fcurves(r, 4, 15, nullptr, nullptr);
    case 60: return true; // dynamic input
    default: return efk_unknown(r, "custom data type", *type);
    }
}

// ParameterRendererCommon::load, from version 15.
bool efk_renderer_common(EfkR& r, EfkNode* n) {
    r.block = "renderer common";
    EfkRenderer& c = n->renderer;
    if (!efk_i32(r, &c.material)) return false;
    if (c.material != 0 && c.material != 6 && c.material != 7 && c.material != 128)
        return efk_unknown(r, "material type", c.material);
    c.distortion = c.material == 6;
    if ((c.material == 0 || c.material == 7) && r.v >= kEfkV16A1 && !efk_f32(r, &c.emissive_scaling)) return false;
    if (c.material != 128) {
        i32 normal = 0;
        if (!efk_i32(r, &c.color_texture) || !efk_i32(r, &normal)) return false;
        if (r.v >= kEfkV16A1 && !efk_skip(r, 20)) return false; // alpha, UV distortion, blend, blend alpha, blend UV distortion
    } else {
        i32 textures = 0, uniforms = 0;
        if (!efk_i32(r, &c.material_index)) return false;
        if (!efk_i32_in(r, &textures, 0, 1024, "material texture count") || !efk_skip(r, (usize)textures * 8)) return false;
        if (!efk_i32_in(r, &uniforms, 0, 1024, "material uniform count") || !efk_skip(r, (usize)uniforms * 16)) return false;
        if (r.v >= kEfkV17A4) {
            i32 gradients = 0;
            if (!efk_i32_in(r, &gradients, 0, 1024, "material gradient count")) return false;
            for (i32 i = 0; i < gradients; i++) {
                EfkGradient g;
                if (!efk_gradient(r, &g)) return false;
            }
        }
    }
    if (!efk_i32_in(r, &c.alpha_blend, 0, 4, "alpha blend") || !efk_i32_in(r, &c.filter, 0, 1, "texture filter") ||
        !efk_i32_in(r, &c.wrap, 0, 2, "texture wrap"))
        return false;
    if (!efk_skip(r, 8)) return false;                          // the second texture's filter and wrap
    if (r.v >= kEfkV16A1 && !efk_skip(r, 5 * 8)) return false; // the five more textures'
    i32 ztest = 0, zwrite = 0;
    if (!efk_i32(r, &ztest) || !efk_i32(r, &zwrite)) return false;
    c.ztest = ztest != 0;
    c.zwrite = zwrite != 0;
    if (!efk_i32(r, &c.fade_in_type)) return false;
    if (c.fade_in_type != 0 && (!efk_f32(r, &c.fade_in_frames) || !efk_f32s(r, c.fade_in_speed, 3))) return false;
    if (!efk_i32(r, &c.fade_out_type)) return false;
    if (c.fade_out_type != 0 && (!efk_f32(r, &c.fade_out_frames) || !efk_f32s(r, c.fade_out_speed, 3))) return false;
    if (!efk_uv(r, 0, &c.uv0)) return false;
    if (r.v >= kEfkV16A1) {
        EfkUv uv;
        for (u32 i = 1; i < 6; i++) {
            uv.type = 0;
            if (!efk_uv(r, i, &uv)) return false;
            if (uv.type != 0) c.other_uvs |= 1u << i;
            if (i == 2 && !efk_skip(r, 4)) return false; // UV distortion intensity
            if (i == 3 && !efk_skip(r, 4)) return false; // texture blend type
            if (i == 5 && !efk_skip(r, 4)) return false; // blend UV distortion intensity
        }
    }
    // 1801: the UV's horizontal flip probability, not read.
    if (r.v >= 10 && !efk_i32(r, &c.color_bind)) return false;
    if (r.v >= 9 && !efk_f32(r, &c.distortion_intensity)) return false;
    return efk_custom_data(r, &c.custom_data[0]) && efk_custom_data(r, &c.custom_data[1]);
}

// ParameterAlphaCutoff::load, from 1600.
bool efk_alpha_cutoff(EfkR& r, EfkNode* n) {
    r.block = "alpha cutoff";
    i32 size = 0;
    if (!efk_i32(r, &n->alpha_cutoff_type) || !efk_i32(r, &size)) return false;
    bool uses = false;
    switch (n->alpha_cutoff_type) {
    case 0: { // an equation, the threshold
        if (size != 8) return efk_fail(r, "its size is %d, not 8", size);
        EfkR s = r;
        if (!efk_ref_one(s, &uses) || !efk_f32(s, &n->alpha_cutoff_threshold)) return false;
        break;
    }
    case 1:
        if (size != 48) return efk_fail(r, "its size is %d, not 48", size);
        break;
    case 2: {
        EfkEasingF e;
        if (size < 0 || size > 64 * 1024) return efk_fail(r, "its size %d is outside 0..65536", size);
        if (!efk_easing_f(r, size, kEfkV16A1, &e, &uses)) return false;
        break;
    }
    case 3: {
        if (size < 0 || size > 1024 * 1024) return efk_fail(r, "its size %d is outside 0..1048576", size);
        EfkR s = r;
        if (!efk_fcurve_scalar(s)) return false;
        break;
    }
    default: return efk_unknown(r, "alpha cutoff type", n->alpha_cutoff_type);
    }
    if (!efk_skip(r, (usize)size)) return false;
    if (!efk_f32(r, &n->edge_threshold) || !efk_rgba(r, &n->edge_color)) return false;
    if (r.v >= kEfkV16A7) return efk_f32(r, &n->edge_color_scaling);
    i32 scaling = 0;
    if (!efk_i32(r, &scaling)) return false;
    n->edge_color_scaling = (f32)scaling;
    return true;
}

// TextureUVTypeParameter::Load (ribbons and tracks).
bool efk_texture_uv_type(EfkR& r, EfkUvType* out) {
    if (!efk_i32(r, &out->type)) return false;
    switch (out->type) {
    case 0: return true;
    case 1: return efk_skip(r, 16); // tile edge head and tail, loop area begin and end
    case 2: return efk_f32s(r, &out->tile_length, 1);
    default: return efk_unknown(r, "texture UV type", out->type);
    }
}

// EffectNodeSprite::LoadRendererParameter, after the type.
bool efk_sprite(EfkR& r, EfkNode* n) {
    EfkSprite& s = n->sprite;
    if (!efk_i32(r, &s.rendering_order) || !efk_i32_in(r, &s.billboard, 0, 4, "billboard type")) return false;
    if (!efk_color(r, &s.color)) return false;
    if (!efk_i32(r, &s.vertex_color_mode)) return false;
    if (s.vertex_color_mode == 1) {
        for (u32 i = 0; i < 4; i++) {
            if (!efk_rgba(r, &s.vertex_colors[i])) return false;
        }
    } else if (s.vertex_color_mode != 0) {
        return efk_unknown(r, "vertex color mode", s.vertex_color_mode);
    }
    if (!efk_i32(r, &s.vertex_position_mode)) return false;
    if (s.vertex_position_mode == 1 || (s.vertex_position_mode == 0 && r.v >= 8)) {
        for (u32 i = 0; i < 4; i++) {
            if (!efk_f32s(r, s.vertex_positions[i], 2)) return false;
        }
    } else if (s.vertex_position_mode != 0) {
        return efk_unknown(r, "vertex position mode", s.vertex_position_mode);
    }
    return true;
}

// EffectNodeRibbon::LoadRendererParameter, after the type.
bool efk_ribbon(EfkR& r, EfkNode* n) {
    EfkRibbon& rb = n->ribbon;
    i32 position_mode = 0, viewpoint = 0;
    if (r.v >= 15 && !efk_texture_uv_type(r, &rb.uv)) return false;
    if (r.v >= kEfkV17A1 && !efk_skip(r, 4)) return false; // time type
    if (!efk_i32(r, &viewpoint) || !efk_color(r, &rb.color)) return false;
    rb.viewpoint = viewpoint != 0;
    if (!efk_i32(r, &rb.color_mode)) return false;
    if (rb.color_mode == 1) {
        if (!efk_rgba(r, &rb.left_color) || !efk_rgba(r, &rb.right_color)) return false;
    } else if (rb.color_mode != 0) {
        return efk_unknown(r, "ribbon color mode", rb.color_mode);
    }
    if (!efk_i32(r, &position_mode)) return false;
    if (position_mode == 1 || (position_mode == 0 && r.v >= 8)) {
        if (!efk_f32s(r, &rb.left, 1) || !efk_f32s(r, &rb.right, 1)) return false;
    } else if (position_mode != 0) {
        return efk_unknown(r, "ribbon position mode", position_mode);
    }
    return r.v < 13 || efk_skip(r, 4); // spline division
}

// EffectNodeRing::LoadSingleParameter, read as version `v`.
bool efk_ring_value(EfkR& r, i32 v, EfkRingValue* out) {
    bool uses = false;
    if (!efk_i32(r, &out->type)) return false;
    switch (out->type) {
    case 0: return efk_f32(r, &out->fixed);
    case 1: return efk_randf(r, &out->random);
    case 2: return efk_float_easing(r, v, &out->easing, &uses);
    default: return efk_unknown(r, "ring value type", out->type);
    }
}

bool efk_randv2(EfkR& r, EfkRandV2* v) { return efk_f32s(r, v->max, 2) && efk_f32s(r, v->min, 2); }

// EffectNodeRing::LoadLocationParameter.
bool efk_ring_location(EfkR& r, EfkRingLocation* out) {
    if (!efk_i32(r, &out->type)) return false;
    switch (out->type) {
    case 0: return efk_f32s(r, out->fixed, 2);
    case 1: return efk_randv2(r, &out->p) && efk_randv2(r, &out->v) && efk_randv2(r, &out->a);
    case 2: return efk_randv2(r, &out->start) && efk_randv2(r, &out->end) && efk_f32s(r, out->speed, 3);
    default: return efk_unknown(r, "ring location type", out->type);
    }
}

// EffectNodeRing::LoadRendererParameter, after the type. Before 1500 the shape was a viewing
// angle; efk_read reads 1500 on, where a version below 15 cannot occur.
bool efk_ring(EfkR& r, EfkNode* n) {
    EfkRing& g = n->ring;
    if (!efk_skip(r, 4) || !efk_i32_in(r, &g.billboard, 0, 4, "billboard type")) return false; // rendering order, billboard
    g.ending_angle.fixed = 360.0f;
    if (r.v >= 15) {
        if (!efk_i32(r, &g.shape)) return false;
        if (g.shape == 1) {
            if (!efk_f32(r, &g.starting_fade) || !efk_f32(r, &g.ending_fade) ||
                !efk_ring_value(r, r.v, &g.starting_angle) || !efk_ring_value(r, r.v, &g.ending_angle))
                return false;
        } else if (g.shape != 0) {
            return efk_unknown(r, "ring shape", g.shape);
        }
    }
    if (!efk_i32_in(r, &g.vertex_count, 0, 65536, "ring vertex count")) return false;
    EfkRingValue viewing; // the old viewing angle, always as version 15
    if (!efk_ring_value(r, kEfkV15, &viewing)) return false;
    if (!efk_ring_location(r, &g.outer) || !efk_ring_location(r, &g.inner) ||
        !efk_ring_value(r, r.v, &g.center_ratio))
        return false;
    return efk_color(r, &g.outer_color) && efk_color(r, &g.center_color) && efk_color(r, &g.inner_color);
}

// EffectNodeModel::LoadRendererParameter, after the type.
bool efk_model(EfkR& r) {
    i32 mode = 0;
    if (r.v >= kEfkV16A3 && !efk_i32(r, &mode)) return false;
    if (mode == 0) { // a file: its magnification (version 7), the model's index
        if (r.v >= 7 && !efk_skip(r, 4)) return false;
        if (!efk_skip(r, 4)) return false;
    } else if (mode == 1) { // procedural: the index
        if (!efk_skip(r, 4)) return false;
    } else if (mode == 2) {
        // external: from 1802 an index, not read
    } else {
        return efk_unknown(r, "model reference", mode);
    }
    if (r.v >= 12 && !efk_skip(r, 4)) return false; // billboard
    if (!efk_skip(r, 4)) return false;              // culling
    EfkColor color;
    if (!efk_color(r, &color)) return false;
    if (r.v >= kEfkV16A1 && r.v < kEfkV16A3) { // 1600 and 1601 kept the model's falloff here
        i32 falloff = 0;
        if (!efk_i32(r, &falloff)) return false;
        if (falloff == 1 && !efk_skip(r, 16)) return false;
    }
    return true;
}

// EffectNodeTrack::LoadRendererParameter, after the type.
bool efk_track(EfkR& r, EfkNode* n) {
    EfkTrack& t = n->track;
    if (r.v >= 15 && !efk_texture_uv_type(r, &t.uv)) return false;
    for (u32 i = 0; i < 3; i++) { // size front, middle, back
        i32 type = 0;
        if (!efk_i32(r, &type)) return false;
        if (type != 0) return efk_unknown(r, "track size type", type);
        if (!efk_f32s(r, &t.sizes[i], 1)) return false;
    }
    if (r.v >= 13 && !efk_skip(r, 4)) return false;        // spline division
    if (r.v >= kEfkV17A1 && !efk_skip(r, 8)) return false; // smoothing, time type
    for (u32 i = 0; i < 6; i++) {
        if (!efk_color(r, &t.colors[i])) return false;
    }
    return true;
}

// LoadRendererParameter of the node's type: the type again, which must match, then its own.
bool efk_renderer(EfkR& r, EfkNode* n) {
    r.block = "renderer";
    i32 type = 0;
    if (!efk_i32(r, &type)) return false;
    if (type != (i32)n->type) return efk_fail(r, "the renderer's type is %d, the node's %d", type, (i32)n->type);
    switch (n->type) {
    case EfkNodeType::Sprite: return efk_sprite(r, n);
    case EfkNodeType::Ribbon: return efk_ribbon(r, n);
    case EfkNodeType::Ring: return efk_ring(r, n);
    case EfkNodeType::Model: return efk_model(r);
    case EfkNodeType::Track: return efk_track(r, n);
    default: return true;
    }
}

// ParameterSound::Load.
bool efk_sound(EfkR& r, EfkNode* n) {
    r.block = "sound";
    i32 type = 0;
    if (!efk_i32(r, &type)) return false;
    if (type == 0) return true;
    if (type != 1) return efk_unknown(r, "sound type", type);
    n->sound = true;
    return efk_skip(r, 4 + 8 + 8 + 4 + 8 + 4 + 8); // wave, volume, pitch, pan type, pan, distance, delay
}

// LoadGpuParticlesParameter.
bool efk_gpu_particles(EfkR& r) {
    r.block = "GPU particles";
    u8 shape = 0, scale = 0, color = 0;
    if (!efk_skip(r, 4 + 4 + 4 + 8) || !efk_u8(r, &shape) || !efk_skip(r, 1)) return false;
    static const u32 shape_bytes[] = {0, 28, 20, 4, 8}; // point, line, circle, sphere, model
    if (shape > 4) return efk_unknown(r, "GPU emit shape", shape);
    if (!efk_skip(r, shape_bytes[shape])) return false;
    if (!efk_skip(r, 32 + 48) || !efk_u8(r, &scale)) return false; // velocity, rotation
    if (scale == 0) {
        if (!efk_skip(r, 32)) return false;
    } else if (scale == 2) {
        if (!efk_skip(r, 76)) return false;
    } else {
        return efk_unknown(r, "GPU scale type", scale);
    }
    // Forces; blend, z write, z test; render shape, data, size; color inherit, then its type
    // and color space.
    if (!efk_skip(r, 60 + 3 + 9 + 1) || !efk_u8(r, &color) || !efk_skip(r, 1)) return false;
    static const u32 color_bytes[] = {4, 8, 28, 128, 128}; // fixed, random, easing, F-curve and gradient (baked)
    if (color > 4) return efk_unknown(r, "GPU color type", color);
    return efk_skip(r, color_bytes[color] + 12 + 1 + 16 + 4 + 4); // emissive, fades; material, textures
}

bool efk_node(EfkR& r, u32 parent, u32 index_in_parent);

// EffectNodeImplemented::Create and LoadParameter, then the children.
bool efk_node(EfkR& r, u32 parent, u32 index_in_parent) {
    if (r.depth > kEfkDepthMax) return efk_fail(r, "the tree is deeper than %u", kEfkDepthMax);
    r.path[r.depth++] = index_in_parent;
    r.block = "node type";
    i32 type = 0;
    if (!efk_i32(r, &type)) return false;
    if (type != -1 && type != 0 && (type < 2 || type > 6)) return efk_unknown(r, "node type", type);
    u32 self = r.fx->nodes.len;
    EfkNode& pushed = r.fx->nodes.push(EfkNode{});
    pushed.type = (EfkNodeType)type;
    pushed.parent = parent;
    EfkNode n = pushed; // read into a copy: the array may move while the children are read

    if (n.type != EfkNodeType::Root) {
        r.block = "node header";
        if (r.v >= 10) {
            i32 rendered = 0;
            if (!efk_i32(r, &rendered)) return false;
            n.rendered = rendered != 0;
        }
        if (r.v >= 13 && !efk_i32(r, &n.rendering_priority)) return false;
        if (!efk_common(r, &n)) return false;
        if (r.v >= kEfkV16A1 && (n.common.translation_bind == 4 || n.common.translation_bind == 5)) {
            r.block = "steering behavior";
            if (!efk_skip(r, 16)) return false; // max follow speed, steering speed
        }
        if (!efk_trigger(r)) return false; // before 1802
        if (r.v >= kEfkV17A3) {
            r.block = "LODs";
            if (!efk_skip(r, 8)) return false; // matching LODs, behaviour
        }
        if (!efk_translation(r, &n) || !efk_force_fields(r, &n) || !efk_rotation(r, &n) ||
            !efk_scaling(r, &n) || !efk_spawn(r, &n) || !efk_depth(r, &n) || !efk_kill_rules(r, &n))
            return false;
        if (r.samples18) { // the 1800 samples' collisions: on, bounce, height, world space
            r.block = "collisions";
            i32 on = 0;
            if (!efk_i32(r, &on) || !efk_skip(r, 12)) return false;
            n.collisions = on > 0;
        }
        // 1801: collisions (40 bytes), not read.
        if (!efk_renderer_common(r, &n)) return false;
        if (r.v >= kEfkV16A1) {
            r.block = "alpha cutoff";
            bool enabled = true;
            if (r.v >= kEfkV16A6) {
                i32 flag = 0;
                if (!efk_i32(r, &flag)) return false;
                enabled = flag == 1;
            }
            if (enabled) {
                if (!efk_alpha_cutoff(r, &n)) return false;
                n.alpha_cutoff = n.alpha_cutoff_type != 0 || n.alpha_cutoff_threshold != 0.0f;
            }
        }
        if (r.v >= kEfkV16A3) {
            r.block = "falloff";
            i32 flag = 0;
            if (!efk_i32(r, &flag)) return false;
            n.falloff = flag == 1;
            if (n.falloff && (!efk_i32(r, &n.falloff_blend) || !efk_rgba(r, &n.falloff_begin) ||
                              !efk_rgba(r, &n.falloff_end) || !efk_f32(r, &n.falloff_pow)))
                return false;
        }
        r.block = "soft particle";
        if (r.v >= kEfkV16A4 && !efk_f32(r, &n.soft_far)) return false;
        if (r.v >= kEfkV16A5 && (!efk_f32(r, &n.soft_near) || !efk_f32(r, &n.soft_near_offset))) return false;
        if (!efk_renderer(r, &n) || !efk_sound(r, &n)) return false;
        if (r.v >= kEfkV18A1 && !r.samples18) {
            r.block = "GPU particles";
            i32 enabled = 0;
            if (!efk_i32(r, &enabled)) return false;
            n.gpu_particles = enabled != 0;
            if (n.gpu_particles && !efk_gpu_particles(r)) return false;
        }
    }

    r.block = "children";
    i32 count = 0;
    if (!efk_i32_in(r, &count, 0, 1024, "the child count")) return false;
    if (!efk_need(r, (usize)count * 8)) return false; // the runtime's CanReadElements(count, 8)
    n.first_child = r.fx->children.len;
    n.child_count = (u32)count;
    r.fx->children.push_n((u32)count);
    r.fx->nodes[self] = n;
    for (i32 i = 0; i < count; i++) {
        r.fx->children[n.first_child + (u32)i] = r.fx->nodes.len;
        if (!efk_node(r, self, (u32)i)) return false;
    }
    r.depth--;
    return true;
}

} // namespace

bool efk_find_bin(const u8* data, usize size, const u8** body, usize* body_size, char* err, usize err_cap) {
    if (!data || size < 8 || memcmp(data, "EFKE", 4) != 0) {
        format(err, err_cap, "not an .efkefc (no EFKE)");
        return false;
    }
    char seen[120] = "";
    usize seen_len = 0;
    usize off = 8;
    while (off < size) {
        if (size - off < 8) break;
        u32 chunk = 0;
        memcpy(&chunk, data + off + 4, 4);
        const u8* tag = data + off;
        off += 8;
        if (chunk > size - off) {
            format(err, err_cap, "the %.4s chunk's size %u passes the file's end", (const char*)tag, chunk);
            return false;
        }
        if (memcmp(tag, "BIN_", 4) == 0 && chunk >= 8 && memcmp(data + off, "SKFE", 4) == 0) {
            i32 v = 0;
            memcpy(&v, data + off + 4, 4);
            // The first BIN_, as the runtime takes it: a later one may be an older copy that does
            // not read (11 of Effekseer's samples carry a 1610 one, then a broken 1500 one).
            if (v >= KV_EFK_VERSION_15 && v <= KV_EFK_VERSION_18) {
                *body = data + off;
                *body_size = chunk;
                return true;
            }
            if (seen_len < sizeof seen) {
                i32 w = format(seen + seen_len, sizeof seen - seen_len, "%s%d", seen_len ? ", " : "", v);
                if (w > 0) seen_len += (usize)w;
            }
            break;
        }
        off += chunk;
    }
    if (seen_len)
        format(err, err_cap, "its binary version is %s; only %d to %d are read", seen, KV_EFK_VERSION_15, KV_EFK_VERSION_18);
    else
        format(err, err_cap, "no BIN_ chunk");
    return false;
}

// efk_read in one layout: the runtime's, or with `samples18` the 1800 samples'.
static bool efk_read_layout(const u8* bin, usize size, bool samples18, EfkEffect* out, char* err, usize err_cap) {
    EfkR r;
    r.samples18 = samples18;
    r.data = bin;
    r.size = bin ? size : 0;
    r.fx = out;
    r.err = err;
    r.err_cap = err_cap;
    if (err && err_cap) err[0] = '\0';

    // The magic, the version.
    if (r.size < 8 || memcmp(bin, "SKFE", 4) != 0) return efk_fail(r, "not a compiled effect (no SKFE)");
    r.off = 4;
    efk_i32(r, &r.v);
    if (r.v < KV_EFK_VERSION_15 || r.v > KV_EFK_VERSION_18)
        return efk_fail(r, "binary version %d; only %d to %d are read", r.v, KV_EFK_VERSION_15, KV_EFK_VERSION_18);
    out->version = r.v;

    // The resources' paths: color, normal and distortion images, sounds, models, materials.
    u32 colors = 0;
    if (!efk_paths(r, "color images", true, &colors)) return false;
    if (r.v >= 9 && (!efk_paths(r, "normal images", false, &out->normal_textures) ||
                     !efk_paths(r, "distortion images", false, &out->distortion_textures)))
        return false;
    if (r.v >= 1 && !efk_paths(r, "sounds", false, &out->sounds)) return false;
    if (r.v >= 6 && !efk_paths(r, "models", false, &out->models)) return false;
    if (r.v >= 15 && !efk_paths(r, "materials", false, &out->materials)) return false;

    // Curves and procedural models (1607 and later here; 1600 to 1606 after the equations).
    auto curves_and_models = [&]() {
        if (!efk_paths(r, "curves", false, &out->curves)) return false;
        r.block = "procedural models";
        i32 count = 0;
        if (!efk_i32_in(r, &count, 0, kEfkElementCountMax, "the count")) return false;
        out->procedural_models = (u32)count;
        for (i32 i = 0; i < count; i++) {
            if (!efk_procedural_model(r)) return false;
        }
        return true;
    };
    if (r.v >= kEfkV16A8 && !curves_and_models()) return false;

    // Dynamic inputs' defaults and the dynamic equations (compiled scripts, skipped whole).
    if (r.v >= 14) {
        r.block = "dynamic inputs";
        i32 inputs = 0, equations = 0;
        if (!efk_i32_in(r, &inputs, 0, kEfkElementCountMax, "the count") || !efk_skip(r, (usize)inputs * 4))
            return false;
        r.block = "dynamic equations";
        if (!efk_i32_in(r, &equations, 0, kEfkElementCountMax, "the count")) return false;
        out->dynamic_equations = (u32)equations;
        for (i32 i = 0; i < equations; i++) {
            i32 bytes = 0;
            if (!efk_i32_in(r, &bytes, 0, kEfkDynamicBinaryMax, "an equation's size") || !efk_skip(r, (usize)bytes))
                return false;
        }
    }
    if (r.v < kEfkV16A8 && r.v >= kEfkV16A1 && !curves_and_models()) return false;

    // The rendering nodes' count and threshold, the magnification, the random seed, culling, LODs.
    r.block = "effect settings";
    i32 ignored = 0;
    if (r.v >= 13 && (!efk_i32_in(r, &ignored, 0, kEfkElementCountMax, "rendering node count") ||
                      !efk_i32_in(r, &ignored, 0, kEfkElementCountMax, "rendering node threshold")))
        return false;
    if (r.v >= 2 && !efk_f32(r, &out->magnification)) return false;
    if (r.v >= 11 && !efk_skip(r, 4)) return false;
    if (r.v >= 9) {
        i32 culling = 0;
        if (!efk_i32(r, &culling)) return false;
        if (culling == 1 && !efk_skip(r, 16)) return false; // the sphere's radius and center
    }
    if (r.v >= kEfkV17A3 && !efk_skip(r, 12)) return false; // three LOD distances

    // The nodes, from the root.
    if (!efk_node(r, ~0u, 0)) return false;
    if (out->nodes.len == 0 || out->nodes[0].type != EfkNodeType::Root) {
        r.depth = 0;
        r.block = "nodes";
        return efk_fail(r, "the first node is not the root");
    }
    out->end = r.off;
    return true;
}

bool efk_read(const u8* bin, usize size, EfkEffect* out, char* err, usize err_cap) {
    if (efk_read_layout(bin, size, false, out, err, err_cap)) return true;
    if (out->version != KV_EFK_VERSION_18) return false;
    // EffekseerForCpp 1.80.8 reads 1800 with a GPU particles flag on every node and no
    // collisions; the 1800 files Effekseer wrote (its samples) have 16 bytes of collisions
    // after the kill rules and no GPU flag. Read as the runtime does first, then as they are.
    char first[400];
    format(first, sizeof first, "%s", err ? err : "");
    efk_free(out);
    char second[400];
    if (efk_read_layout(bin, size, true, out, second, sizeof second)) {
        out->samples_1800_layout = true;
        if (err && err_cap) err[0] = '\0';
        return true;
    }
    format(err, err_cap, "%s (and in the 1800 samples' layout, %s)", first, second);
    return false;
}

void efk_free(EfkEffect* fx) {
    fx->color_textures.free();
    fx->text.free();
    fx->nodes.free();
    fx->children.free();
    fx->keys.free();
    *fx = EfkEffect{};
}

} // namespace kv
