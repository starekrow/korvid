// goldberg's model cook (model_cook.h).
#include "model_cook.h"
#include "korvid/cgltf/cgltf.h"
#include "korvid/core/arena.h"
#include "korvid/core/format.h"
#include "korvid/core/json.h"
#include "korvid/core/memory.h"
#include "korvid/core/path.h"
#include "korvid/image/png.h"
#include "korvid/lok/level.h"
#include "korvid/math/math3.h"
#include "korvid/meshopt/meshoptimizer.h"
#include "korvid/mikktspace/mikktspace.h"
#include "korvid/mok/ktex.h"
#include "korvid/mok/mok.h"
#include "korvid/navbake/bake.h"
#include "korvid/platform/io.h"
#include "korvid/platform/process.h"
#include "korvid/tilemap/tilemap.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

namespace kv {

namespace {

void sayf(const CookOut& o, const char* fmt, ...) KV_PRINTF(2, 3);
void sayf(const CookOut& o, const char* fmt, ...) {
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vformat(line, sizeof line, fmt, ap);
    va_end(ap);
    if (o.say) o.say(o.user, line);
}

// "dir/sub/name.ext" -> "dir/sub"; "" when there is no slash.
void dir_of(const char* path, PathBuf& out) {
    const char* slash = strrchr(path, '/');
    out.clear();
    if (slash) out.setf("%.*s", (int)(slash - path), path);
}

// "name.glb" -> "name" (up to the first dot of the last part).
void stem_of(const char* path, PathBuf& out) {
    const char* slash = strrchr(path, '/');
    const char* name = slash ? slash + 1 : path;
    const char* dot = strchr(name, '.');
    out.setf("%.*s", (int)(dot ? dot - name : (i32)strlen(name)), name);
}

// A file name made safe: letters, digits, '-', '_' and '.', the rest '_'.
void safe_name(const char* in, LocalPath& out) {
    char buf[200];
    u32 n = 0;
    for (const char* p = in; *p && n + 1 < sizeof buf; ++p) {
        char ch = *p;
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
        buf[n++] = ok ? ch : '_';
    }
    buf[n] = 0;
    out.set(n ? buf : "image");
}

// What the cook made, read back as a program will read it: a writer's mistake fails the cook,
// not the game. The bytes are copied to 16-aligned memory, as a loaded file is.
bool check_back(const Array<u8>& bytes, bool model, const char** why) {
    u8* p = (u8*)alloc_in(mem_general(), bytes.len ? bytes.len : 16, 16);
    if (!p) { *why = "no memory to read it back"; return false; }
    memcpy(p, bytes.data, bytes.len);
    bool ok;
    if (model) { MokView v; ok = mok_read(p, bytes.len, &v, why); }
    else { KtexView v; ok = ktex_read(p, bytes.len, &v, why); }
    free_in(mem_general(), p, bytes.len ? bytes.len : 16);
    return ok;
}

bool write_bytes(const char* path, const Array<u8>& bytes) {
    LocalPath dir;
    dir_of(path, dir);
    if (!dir.empty()) io_make_dirs(dir.c_str());
    return io_write_file(path, bytes.data, bytes.len);
}

// ---- textures -------------------------------------------------------------------------------

// An image as decoded RGBA8; false (and said) when it cannot be.
bool decode_image(const u8* data, usize size, const char* what, PngImage& img, const CookOut& o) {
    const char* why = nullptr;
    if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        img = PngImage{};
        if (cook_decode_jpeg(data, size, &img.rgba, &img.width, &img.height)) return true;
        sayf(o, "%s: a JPEG that does not decode", what);
        return false;
    }
    if (!png_decode(data, size, mem_general(), img, &why)) {
        sayf(o, "%s: %s", what, why ? why : "not a PNG");
        return false;
    }
    return true;
}

// ---- the glTF cook ----------------------------------------------------------------------------

enum class Slot : u8 { Color, Data };

struct TexKey { const cgltf_image* image; Slot slot; };

// What a node's name and custom properties say of it as a collider.
enum class ColShape : u8 { None, Hull, Mesh, Box, Sphere, Capsule, Visual };
struct ColNode {
    ColShape shape = ColShape::None;
    u32      layer = 1, surface = 0;
};

// Plain data, good zeroed: gltf_close gives back what it holds.
struct GltfCook {
    const CookOut* o;
    const char*    in;
    const char*    asset;
    const char*    out_dir;
    PathBuf        asset_dir, stem, in_dir;
    cgltf_data*    data = nullptr;
    MokWriter      w;
    Array<TexKey>  textures;  // cooked, by image and slot
    Array<u32>     texture_path; // its asset path's string offset
    bool           failed = false;
    CookNames      names;
    Array<ColNode> col;      // a node each: whether it is a collider, and of what
};


// The asset path of a file beside the source, from a glTF uri (percent-decoded).
void use_uri(GltfCook& c, const char* uri) {
    if (!uri || !strncmp(uri, "data:", 5) || strstr(uri, "://")) return;
    char decoded[400];
    format(decoded, sizeof decoded, "%s", uri);
    cgltf_decode_uri(decoded);
    char path[600];
    if (c.asset_dir.empty()) format(path, sizeof path, "%s", decoded);
    else format(path, sizeof path, "%s/%s", c.asset_dir.c_str(), decoded);
    if (c.o->use) c.o->use(c.o->user, path);
}

// A texture view's image cooked for its slot (once per image and slot), its asset path's
// string offset; kMokNone when it has none or it would not cook.
u32 cook_texture(GltfCook& c, const cgltf_texture* t, Slot slot) {
    if (!t || !t->image) return kMokNone;
    const cgltf_image* image = t->image;
    for (u32 i = 0; i < c.textures.len; ++i)
        if (c.textures[i].image == image && c.textures[i].slot == slot) return c.texture_path[i];
    u32 index = (u32)(image - c.data->images);
    const u8* bytes = nullptr;
    usize size = 0;
    IoBytes file;
    if (image->buffer_view) {
        bytes = cgltf_buffer_view_data(image->buffer_view);
        size = image->buffer_view->size;
    } else if (image->uri && !strncmp(image->uri, "data:", 5)) {
        sayf(*c.o, "image %u: a data: uri, which the cook does not read; put it in a file or the .glb", index);
        return kMokNone;
    } else if (image->uri) {
        char decoded[400];
        format(decoded, sizeof decoded, "%s", image->uri);
        cgltf_decode_uri(decoded);
        char path[800];
        format(path, sizeof path, "%s%s%s", c.in_dir.c_str(), c.in_dir.empty() ? "" : "/", decoded);
        if (!io_read_file(path, &file)) { sayf(*c.o, "image %u: cannot read '%s'", index, decoded); return kMokNone; }
        bytes = file.data;
        size = file.size;
    }
    if (!bytes) return kMokNone;
    PngImage img;
    char what[64];
    format(what, sizeof what, "image %u", index);
    bool ok = decode_image(bytes, size, what, img, *c.o);
    file.free();
    if (!ok) { c.failed = true; return kMokNone; }
    // Its name: the image's, its file's, or its index.
    LocalPath base;
    if (image->name && *image->name) safe_name(image->name, base);
    else if (image->uri && strncmp(image->uri, "data:", 5)) { LocalPath st; stem_of(image->uri, st); safe_name(st.c_str(), base); }
    else base.setf("image%u", index);
    const char* suffix = slot == Slot::Color ? "color" : "data";
    Array<u8> out;
    out.alloc = mem_general();
    ktex_make(img.rgba, img.width, img.height, slot == Slot::Color ? KtexFormat::RGBA8_SRGB : KtexFormat::RGBA8_UNORM, true, out);
    free_in(mem_general(), img.rgba, (usize)img.width * img.height * 4);
    char file_path[800], asset_path[800];
    format(file_path, sizeof file_path, "%s/%s/%s.%s.ktex", c.out_dir, c.stem.c_str(), base.c_str(), suffix);
    if (c.asset_dir.empty()) format(asset_path, sizeof asset_path, "%s/%s.%s.ktex", c.stem.c_str(), base.c_str(), suffix);
    else format(asset_path, sizeof asset_path, "%s/%s/%s.%s.ktex", c.asset_dir.c_str(), c.stem.c_str(), base.c_str(), suffix);
    // Two images of one name and slot: the second is told apart by its index.
    for (u32 i = 0; i < c.texture_path.len; ++i)
        if (!strcmp(c.w.strings.data + c.texture_path[i], asset_path)) {
            format(file_path, sizeof file_path, "%s/%s/%s.%u.%s.ktex", c.out_dir, c.stem.c_str(), base.c_str(), index, suffix);
            if (c.asset_dir.empty()) format(asset_path, sizeof asset_path, "%s/%s.%u.%s.ktex", c.stem.c_str(), base.c_str(), index, suffix);
            else format(asset_path, sizeof asset_path, "%s/%s/%s.%u.%s.ktex", c.asset_dir.c_str(), c.stem.c_str(), base.c_str(), index, suffix);
            break;
        }
    const char* why = nullptr;
    if (!check_back(out, false, &why)) { sayf(*c.o, "%s: the cook made a .ktex its reader refuses (%s)", file_path, why); out.free(); c.failed = true; return kMokNone; }
    bool wrote = write_bytes(file_path, out);
    out.free();
    if (!wrote) { sayf(*c.o, "cannot write '%s'", file_path); c.failed = true; return kMokNone; }
    u32 at = c.w.add_string(asset_path);
    c.textures.push(TexKey{image, slot});
    c.texture_path.push(at);
    return at;
}

MokTexture texture_ref(GltfCook& c, const cgltf_texture_view& v, Slot slot) {
    MokTexture t{};
    t.path = cook_texture(c, v.texture, slot);
    t.uv_set = (u8)(v.has_transform && v.transform.has_texcoord ? v.transform.texcoord : v.texcoord);
    if (t.uv_set > 1) { sayf(*c.o, "a texture on uv set %u: only sets 0 and 1 are kept; drawn with set 0", t.uv_set); t.uv_set = 0; }
    t.mag_linear = 1;
    t.min_filter = 2;
    t.scale[0] = t.scale[1] = 1.0f;
    if (const cgltf_sampler* s = v.texture ? v.texture->sampler : nullptr) {
        if (s->mag_filter == 9728) t.mag_linear = 0;
        switch (s->min_filter) {
        case 9728: case 9984: t.min_filter = 0; break; // NEAREST, NEAREST_MIPMAP_NEAREST
        case 9729: case 9985: t.min_filter = 1; break; // LINEAR, LINEAR_MIPMAP_NEAREST
        default: t.min_filter = 2; break;
        }
        auto wrap = [](cgltf_int w) -> u8 { return w == 33071 ? 1 : w == 33648 ? 2 : 0; };
        t.wrap_s = wrap(s->wrap_s);
        t.wrap_t = wrap(s->wrap_t);
    }
    if (v.has_transform) {
        t.offset[0] = v.transform.offset[0]; t.offset[1] = v.transform.offset[1];
        t.rotation = v.transform.rotation;
        t.scale[0] = v.transform.scale[0]; t.scale[1] = v.transform.scale[1];
    }
    return t;
}

void cook_materials(GltfCook& c) {
    for (cgltf_size i = 0; i < c.data->materials_count; ++i) {
        const cgltf_material& m = c.data->materials[i];
        MokMaterial r{};
        r.name = m.name ? c.w.add_string(m.name) : kMokNone;
        r.alpha_mode = m.alpha_mode == cgltf_alpha_mode_mask ? (u32)MokAlpha::Mask : m.alpha_mode == cgltf_alpha_mode_blend ? (u32)MokAlpha::Blend : (u32)MokAlpha::Opaque;
        r.alpha_cutoff = m.alpha_cutoff;
        r.flags = (m.double_sided ? kMokDoubleSided : 0u) | (m.unlit ? kMokUnlit : 0u);
        r.base_color[0] = r.base_color[1] = r.base_color[2] = r.base_color[3] = 1.0f;
        r.metallic = r.roughness = 1.0f;
        r.normal_scale = r.occlusion_strength = 1.0f;
        r.emissive_strength = 1.0f;
        MokTexture none{};
        none.path = kMokNone;
        none.scale[0] = none.scale[1] = 1.0f;
        r.base_color_tex = r.metal_rough_tex = r.normal_tex = r.occlusion_tex = r.emissive_tex = none;
        if (m.has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness& p = m.pbr_metallic_roughness;
            for (u32 k = 0; k < 4; ++k) r.base_color[k] = p.base_color_factor[k];
            r.metallic = p.metallic_factor;
            r.roughness = p.roughness_factor;
            r.base_color_tex = texture_ref(c, p.base_color_texture, Slot::Color);
            r.metal_rough_tex = texture_ref(c, p.metallic_roughness_texture, Slot::Data);
        }
        if (m.has_pbr_specular_glossiness) sayf(*c.o, "material %u: specular-glossiness (KHR_materials_pbrSpecularGlossiness), drawn as metal/roughness from its defaults", (u32)i);
        r.normal_tex = texture_ref(c, m.normal_texture, Slot::Data);
        r.normal_scale = m.normal_texture.scale;
        r.occlusion_tex = texture_ref(c, m.occlusion_texture, Slot::Data);
        r.occlusion_strength = m.occlusion_texture.scale;
        r.emissive_tex = texture_ref(c, m.emissive_texture, Slot::Color);
        for (u32 k = 0; k < 3; ++k) r.emissive[k] = m.emissive_factor[k];
        if (m.has_emissive_strength) r.emissive_strength = m.emissive_strength.emissive_strength;
        if (r.normal_tex.path == kMokNone) r.normal_scale = 1.0f;
        if (r.occlusion_tex.path == kMokNone) r.occlusion_strength = 1.0f;
        c.w.materials.push(r);
    }
}

// ---- meshes ---------------------------------------------------------------------------------

// A triangle list's corners as floats, before quantizing.
struct Corner {
    f32 pos[3], nrm[3], tan[4], uv0[2], uv1[2], col[4];
    MokSkinVertex skin; // with joints: its four, quantized
};

// A vertex's joints and weights, from as many JOINTS_n/WEIGHTS_n sets as it has: the four
// heaviest kept (ties to the lower joint), made to sum to one, quantized to bytes that sum
// to exactly 255, the remainder on the heaviest. False when a kept joint is past 255 (a
// skin has at most 240). `more` is set when a vertex had more than four weights.
bool skin_vertex(const u32* joints, const f32* weights, u32 n, MokSkinVertex* out, bool* more) {
    // Every (joint, weight) with weight, heaviest first, ties to the lower joint: at most
    // sixteen, so a plain insertion sort.
    u32 j[16];
    f32 w[16];
    u32 m = 0;
    for (u32 i = 0; i < n && i < 16; ++i) {
        if (!(weights[i] > 0.0f)) continue;
        u32 at = m++;
        while (at > 0 && (weights[i] > w[at - 1] || (weights[i] == w[at - 1] && joints[i] < j[at - 1]))) { j[at] = j[at - 1]; w[at] = w[at - 1]; --at; }
        j[at] = joints[i];
        w[at] = weights[i];
    }
    if (m > 4) *more = true;
    u32 kept = m < 4 ? m : 4;
    *out = MokSkinVertex{};
    if (!kept) { out->weights[0] = 255; return true; } // no weight at all: the first joint has it
    f32 sum = 0.0f;
    for (u32 k = 0; k < kept; ++k) sum += w[k];
    i32 total = 0;
    for (u32 k = 0; k < kept; ++k) {
        if (j[k] > 255) return false;
        i32 q = (i32)(w[k] / sum * 255.0f + 0.5f);
        out->joints[k] = (u8)j[k];
        out->weights[k] = (u8)(q < 0 ? 0 : q > 255 ? 255 : q);
        total += out->weights[k];
    }
    out->weights[0] = (u8)((i32)out->weights[0] + (255 - total));
    return true;
}

struct MikkUser {
    Array<Corner>* corners;
};

int mikk_faces(const SMikkTSpaceContext* ctx) { return (int)(((MikkUser*)ctx->m_pUserData)->corners->len / 3); }
int mikk_verts(const SMikkTSpaceContext*, const int) { return 3; }
void mikk_pos(const SMikkTSpaceContext* ctx, float out[], const int f, const int v) {
    const Corner& k = (*((MikkUser*)ctx->m_pUserData)->corners)[(u32)(f * 3 + v)];
    out[0] = k.pos[0]; out[1] = k.pos[1]; out[2] = k.pos[2];
}
void mikk_nrm(const SMikkTSpaceContext* ctx, float out[], const int f, const int v) {
    const Corner& k = (*((MikkUser*)ctx->m_pUserData)->corners)[(u32)(f * 3 + v)];
    out[0] = k.nrm[0]; out[1] = k.nrm[1]; out[2] = k.nrm[2];
}
void mikk_uv(const SMikkTSpaceContext* ctx, float out[], const int f, const int v) {
    const Corner& k = (*((MikkUser*)ctx->m_pUserData)->corners)[(u32)(f * 3 + v)];
    out[0] = k.uv0[0]; out[1] = k.uv0[1];
}
void mikk_set(const SMikkTSpaceContext* ctx, const float t[], const float sign, const int f, const int v) {
    Corner& k = (*((MikkUser*)ctx->m_pUserData)->corners)[(u32)(f * 3 + v)];
    // MikkTSpace's bitangent follows +v; glTF's uvs run down the image and its normal maps'
    // green runs up it, so glTF's bitangent (cross(normal, tangent) * w) is the other way.
    k.tan[0] = t[0]; k.tan[1] = t[1]; k.tan[2] = t[2]; k.tan[3] = -sign;
}

const cgltf_accessor* attr(const cgltf_primitive& p, cgltf_attribute_type type, int index) {
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type && p.attributes[i].index == index) return p.attributes[i].data;
    return nullptr;
}

// One primitive into the writer: read, expanded to a triangle list, normals and tangents made
// where it has none and needs them, quantized, welded, put in meshoptimizer's orders.
bool cook_primitive(GltfCook& c, const cgltf_primitive& p, u32 mesh_index, u32 prim_index, bool skinned) {
    if (p.type != cgltf_primitive_type_triangles) {
        sayf(*c.o, "mesh %u primitive %u: not triangles (points, lines or strips), left out", mesh_index, prim_index);
        return true;
    }
    if (p.targets_count) sayf(*c.o, "mesh %u primitive %u: morph targets, left out (the base shape is kept)", mesh_index, prim_index);
    const cgltf_accessor* pos = attr(p, cgltf_attribute_type_position, 0);
    if (!pos || !pos->count) { sayf(*c.o, "mesh %u primitive %u: no positions, left out", mesh_index, prim_index); return true; }
    const cgltf_accessor* nrm = attr(p, cgltf_attribute_type_normal, 0);
    const cgltf_accessor* tan = attr(p, cgltf_attribute_type_tangent, 0);
    const cgltf_accessor* uv0 = attr(p, cgltf_attribute_type_texcoord, 0);
    const cgltf_accessor* uv1 = attr(p, cgltf_attribute_type_texcoord, 1);
    const cgltf_accessor* col = attr(p, cgltf_attribute_type_color, 0);
    // Joints and weights, in as many sets as it has, when it is drawn by a skin.
    const cgltf_accessor* jsets[4] = {};
    const cgltf_accessor* wsets[4] = {};
    u32 sets = 0;
    while (skinned && sets < 4 && attr(p, cgltf_attribute_type_joints, (int)sets) && attr(p, cgltf_attribute_type_weights, (int)sets)) {
        jsets[sets] = attr(p, cgltf_attribute_type_joints, (int)sets);
        wsets[sets] = attr(p, cgltf_attribute_type_weights, (int)sets);
        ++sets;
    }
    if (skinned && !sets) sayf(*c.o, "mesh %u primitive %u: drawn by a skin and has no JOINTS_0 and WEIGHTS_0: drawn unskinned", mesh_index, prim_index);
    bool more_than_four = false;
    bool normal_mapped = p.material && p.material->normal_texture.texture;
    usize n = p.indices ? p.indices->count : pos->count;
    if (n % 3) { sayf(*c.o, "mesh %u primitive %u: %u indices, not whole triangles", mesh_index, prim_index, (u32)n); c.failed = true; return false; }
    Array<Corner> corners;
    corners.alloc = mem_general();
    corners.resize_fill(n, Corner{});
    for (usize i = 0; i < n; ++i) {
        cgltf_size v = p.indices ? cgltf_accessor_read_index(p.indices, i) : i;
        if (v >= pos->count) { sayf(*c.o, "mesh %u primitive %u: an index past its vertices", mesh_index, prim_index); corners.free(); c.failed = true; return false; }
        Corner& k = corners[(u32)i];
        cgltf_accessor_read_float(pos, v, k.pos, 3);
        if (nrm) cgltf_accessor_read_float(nrm, v, k.nrm, 3);
        if (tan) cgltf_accessor_read_float(tan, v, k.tan, 4);
        if (uv0) cgltf_accessor_read_float(uv0, v, k.uv0, 2);
        if (uv1) cgltf_accessor_read_float(uv1, v, k.uv1, 2); else { k.uv1[0] = k.uv0[0]; k.uv1[1] = k.uv0[1]; }
        if (sets) {
            u32 js[16];
            f32 ws[16];
            for (u32 s = 0; s < sets; ++s) {
                cgltf_uint ju[4] = {0, 0, 0, 0};
                cgltf_accessor_read_uint(jsets[s], v, ju, 4);
                cgltf_accessor_read_float(wsets[s], v, ws + s * 4, 4);
                for (u32 q = 0; q < 4; ++q) js[s * 4 + q] = (u32)ju[q];
            }
            if (!skin_vertex(js, ws, sets * 4, &k.skin, &more_than_four)) {
                sayf(*c.o, "mesh %u primitive %u: a joint index past 255", mesh_index, prim_index);
                corners.free(); c.failed = true; return false;
            }
        }
        k.col[0] = k.col[1] = k.col[2] = k.col[3] = 1.0f;
        if (col) {
            cgltf_size comps = cgltf_num_components(col->type);
            cgltf_accessor_read_float(col, v, k.col, comps);
            if (comps == 3) k.col[3] = 1.0f;
        }
    }
    // No normals: each triangle's face normal (glTF says flat).
    if (!nrm)
        for (u32 t = 0; t < corners.len; t += 3) {
            vec3 a{corners[t].pos[0], corners[t].pos[1], corners[t].pos[2]};
            vec3 b{corners[t + 1].pos[0], corners[t + 1].pos[1], corners[t + 1].pos[2]};
            vec3 d{corners[t + 2].pos[0], corners[t + 2].pos[1], corners[t + 2].pos[2]};
            vec3 fn = normalize(cross(b - a, d - a));
            for (u32 j = 0; j < 3; ++j) { corners[t + j].nrm[0] = fn.x; corners[t + j].nrm[1] = fn.y; corners[t + j].nrm[2] = fn.z; }
        }
    bool tangents = tan != nullptr;
    if (!tangents && normal_mapped && uv0) {
        MikkUser user{&corners};
        SMikkTSpaceInterface iface{};
        iface.m_getNumFaces = mikk_faces;
        iface.m_getNumVerticesOfFace = mikk_verts;
        iface.m_getPosition = mikk_pos;
        iface.m_getNormal = mikk_nrm;
        iface.m_getTexCoord = mikk_uv;
        iface.m_setTSpaceBasic = mikk_set;
        SMikkTSpaceContext ctx{};
        ctx.m_pInterface = &iface;
        ctx.m_pUserData = &user;
        tangents = genTangSpaceDefault(&ctx) != 0;
        if (!tangents) sayf(*c.o, "mesh %u primitive %u: MikkTSpace made no tangents; its normal map is not drawn", mesh_index, prim_index);
    }
    // The box, and the corners quantized against it.
    aabb3 box = aabb3_empty();
    for (const Corner& k : corners) box = aabb3_grow(box, point3{k.pos[0], k.pos[1], k.pos[2]});
    vec3 ext = box.max - box.min;
    Array<MokVertex> verts;
    verts.alloc = mem_general();
    verts.resize_fill(corners.len, MokVertex{});
    auto unorm = [](f32 v, f32 lo, f32 range) -> u16 {
        if (!(range > 0.0f)) return 0;
        f32 t = (v - lo) / range;
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        return (u16)(i32)(t * 65535.0f + 0.5f);
    };
    for (u32 i = 0; i < corners.len; ++i) {
        const Corner& k = corners[i];
        MokVertex& v = verts[i];
        v.pos[0] = unorm(k.pos[0], box.min.x, ext.x);
        v.pos[1] = unorm(k.pos[1], box.min.y, ext.y);
        v.pos[2] = unorm(k.pos[2], box.min.z, ext.z);
        mok_oct_encode(normalize(vec3{k.nrm[0], k.nrm[1], k.nrm[2]}), v.normal);
        if (tangents) {
            mok_oct_encode(normalize(vec3{k.tan[0], k.tan[1], k.tan[2]}), v.tangent);
            v.handedness = k.tan[3] < 0.0f ? (i16)-32767 : (i16)32767;
        }
        v.uv0[0] = mok_half(k.uv0[0]); v.uv0[1] = mok_half(k.uv0[1]);
        v.uv1[0] = mok_half(k.uv1[0]); v.uv1[1] = mok_half(k.uv1[1]);
        for (u32 q = 0; q < 4; ++q) {
            f32 x = k.col[q] < 0.0f ? 0.0f : k.col[q] > 1.0f ? 1.0f : k.col[q];
            v.color[q] = (u8)(i32)(x * 255.0f + 0.5f);
        }
    }
    if (more_than_four) sayf(*c.o, "mesh %u primitive %u: vertices with more than four weights keep their heaviest four", mesh_index, prim_index);
    // The skin stream beside them, when there is one.
    Array<MokSkinVertex> skin;
    skin.alloc = mem_general();
    if (sets) {
        skin.resize_fill(corners.len, MokSkinVertex{});
        for (u32 i = 0; i < corners.len; ++i) skin[i] = corners[i].skin;
    }
    corners.free();
    // Welded: corners whose quantized bytes are equal (both streams) are one vertex.
    Array<u32> remap;
    remap.alloc = mem_general();
    remap.resize_fill(verts.len, 0u);
    meshopt_Stream streams[2] = {{verts.data, sizeof(MokVertex), sizeof(MokVertex)}, {skin.data, sizeof(MokSkinVertex), sizeof(MokSkinVertex)}};
    usize unique = meshopt_generateVertexRemapMulti(remap.data, nullptr, verts.len, verts.len, streams, sets ? 2 : 1);
    Array<MokVertex> uv;
    uv.alloc = mem_general();
    uv.resize_fill(unique, MokVertex{});
    meshopt_remapVertexBuffer(uv.data, verts.data, verts.len, sizeof(MokVertex), remap.data);
    Array<MokSkinVertex> us;
    us.alloc = mem_general();
    if (sets) {
        us.resize_fill(unique, MokSkinVertex{});
        meshopt_remapVertexBuffer(us.data, skin.data, verts.len, sizeof(MokSkinVertex), remap.data);
    }
    Array<u32> idx;
    idx.alloc = mem_general();
    idx.resize_fill(verts.len, 0u);
    meshopt_remapIndexBuffer(idx.data, nullptr, verts.len, remap.data);
    verts.free();
    skin.free();
    remap.free();
    // The orders: the vertex cache, then overdraw (on the decoded positions), then fetch.
    meshopt_optimizeVertexCache(idx.data, idx.data, idx.len, uv.len);
    Array<f32> fpos;
    fpos.alloc = mem_general();
    fpos.resize_fill(uv.len * 3, 0.0f);
    for (u32 i = 0; i < uv.len; ++i) {
        fpos[i * 3 + 0] = box.min.x + (f32)uv[i].pos[0] / 65535.0f * ext.x;
        fpos[i * 3 + 1] = box.min.y + (f32)uv[i].pos[1] / 65535.0f * ext.y;
        fpos[i * 3 + 2] = box.min.z + (f32)uv[i].pos[2] / 65535.0f * ext.z;
    }
    meshopt_optimizeOverdraw(idx.data, idx.data, idx.len, fpos.data, uv.len, sizeof(f32) * 3, 1.05f);
    fpos.free();
    if (sets) { // the fetch order, the same for both streams
        Array<u32> fetch;
        fetch.alloc = mem_general();
        fetch.resize_fill(uv.len, 0u);
        usize kept = meshopt_optimizeVertexFetchRemap(fetch.data, idx.data, idx.len, uv.len);
        meshopt_remapIndexBuffer(idx.data, idx.data, idx.len, fetch.data);
        meshopt_remapVertexBuffer(uv.data, uv.data, uv.len, sizeof(MokVertex), fetch.data);
        meshopt_remapVertexBuffer(us.data, us.data, us.len, sizeof(MokSkinVertex), fetch.data);
        uv.len = us.len = (u32)kept;
        fetch.free();
    } else {
        meshopt_optimizeVertexFetch(uv.data, idx.data, idx.len, uv.data, uv.len, sizeof(MokVertex));
    }
    // Into the writer.
    MokPrimitive pr{};
    pr.material = p.material ? (u32)(p.material - c.data->materials) : kMokNone;
    pr.vertex_count = uv.len;
    pr.index_count = idx.len;
    pr.index_width = uv.len <= 65535 ? 2 : 4;
    pr.first_vertex = c.w.vertices.len;
    while (c.w.indices.len % 4) c.w.indices.push(0);
    pr.index_offset = c.w.indices.len;
    pr.box_min[0] = box.min.x; pr.box_min[1] = box.min.y; pr.box_min[2] = box.min.z;
    pr.box_max[0] = box.max.x; pr.box_max[1] = box.max.y; pr.box_max[2] = box.max.z;
    sphere3 s = sphere3_of(box);
    pr.sphere[0] = s.center.x; pr.sphere[1] = s.center.y; pr.sphere[2] = s.center.z; pr.sphere[3] = s.radius;
    pr.flags = (tangents ? kMokHasTangents : 0u) | (col ? kMokHasColors : 0u) | (uv1 ? kMokHasUv1 : 0u) | (sets ? kMokHasSkin : 0u);
    pr.first_skin_vertex = sets ? c.w.skin_vertices.len : 0;
    for (const MokVertex& v : uv) c.w.vertices.push(v);
    for (const MokSkinVertex& v : us) c.w.skin_vertices.push(v);
    if (pr.index_width == 2) {
        u8* dst = c.w.indices.push_n(idx.len * 2);
        for (u32 i = 0; i < idx.len; ++i) { u16 x = (u16)idx[i]; memcpy(dst + i * 2, &x, 2); }
    } else {
        memcpy(c.w.indices.push_n(idx.len * 4), idx.data, (usize)idx.len * 4);
    }
    c.w.primitives.push(pr);
    uv.free();
    us.free();
    idx.free();
    return true;
}

// ---- colliders (3D slice 3) -------------------------------------------------------------------

const char* node_name(const cgltf_node& nd) { return nd.name ? nd.name : "(unnamed)"; }

// Whether a node's name says it is a collider: "_col" at its end, or before the ".001"
// Blender puts on a copy.
bool col_name(const char* name) {
    if (!name) return false;
    usize n = strlen(name);
    if (n > 4 && name[n - 4] == '.' && name[n - 3] >= '0' && name[n - 3] <= '9' && name[n - 2] >= '0' && name[n - 2] <= '9' && name[n - 1] >= '0' && name[n - 1] <= '9') n -= 4;
    return n >= 4 && !memcmp(name + n - 4, "_col", 4);
}

// The value of `name` in "ground=1, wall=2". False when it is not there.
bool names_find(const char* map, const char* name, usize len, u32* out) {
    for (const char* p = map ? map : ""; *p;) {
        while (*p == ' ' || *p == ',') ++p;
        const char* key = p;
        while (*p && *p != '=' && *p != ',') ++p;
        const char* key_end = p;
        while (key_end > key && key_end[-1] == ' ') --key_end;
        if (*p != '=') continue;
        ++p;
        u32 value = (u32)strtoul(p, nullptr, 0);
        while (*p && *p != ',') ++p;
        if ((usize)(key_end - key) == len && !memcmp(key, name, len)) { *out = value; return true; }
    }
    return false;
}

// A `layer` or `surface` property: a number as it is, or names from the map, ORed.
bool names_value(GltfCook& c, const cgltf_node& nd, const char* what, const char* map, const JsonValue* v, u32* out) {
    if (!v) return true;
    if (v->type == JsonType::Number) { *out = (u32)json_u64(v, 0); return true; }
    const char* text = json_string(v, nullptr);
    if (!text) { sayf(*c.o, "node '%s': its %s is neither a number nor a name", node_name(nd), what); return false; }
    u32 bits = 0;
    bool any = false;
    for (const char* p = text; *p;) {
        while (*p == ' ' || *p == ',' || *p == '+' || *p == '|') ++p;
        const char* word = p;
        while (*p && *p != ' ' && *p != ',' && *p != '+' && *p != '|') ++p;
        if (p == word) continue;
        u32 one = 0;
        if (*word >= '0' && *word <= '9') one = (u32)strtoul(word, nullptr, 0);
        else if (!names_find(map, word, (usize)(p - word), &one)) {
            sayf(*c.o, "node '%s': its %s '%.*s' is not a name the rules give (\"%ss\": \"%s\")", node_name(nd), what, (int)(p - word), word, what, map ? map : "");
            return false;
        }
        bits |= one;
        any = true;
    }
    if (any) *out = bits;
    return true;
}

// Which nodes are colliders, before the meshes cook: a mesh only colliders use is not drawn.
void find_colliders(GltfCook& c) {
    c.col.alloc = mem_general();
    c.col.resize_fill(c.data->nodes_count, ColNode{});
    for (cgltf_size i = 0; i < c.data->nodes_count && !c.failed; ++i) {
        const cgltf_node& nd = c.data->nodes[i];
        ColNode& cn = c.col[(u32)i];
        MemScope scope; // the extras' tree, for this node
        JsonDoc doc;
        bool parsed = nd.extras.data && json_parse(nd.extras.data, strlen(nd.extras.data), mem_scratch(), doc);
        auto get = [&](const char* key) -> const JsonValue* { return parsed ? json_get(doc, doc.root(), key) : nullptr; };
        const JsonValue* prop = get("collider");
        if (prop || col_name(nd.name)) {
            const char* shape = prop ? json_string(prop, prop->type == JsonType::Bool && json_bool(prop, false) ? "hull" : "") : "hull";
            static const struct { const char* name; ColShape shape; } kinds[] = {
                {"hull", ColShape::Hull}, {"mesh", ColShape::Mesh}, {"box", ColShape::Box}, {"sphere", ColShape::Sphere}, {"capsule", ColShape::Capsule}, {"visual", ColShape::Visual}};
            for (const auto& k : kinds)
                if (!strcmp(shape, k.name)) cn.shape = k.shape;
            if (prop && prop->type == JsonType::Bool && !json_bool(prop, true)) {
                cn.shape = ColShape::None; // collider = false: an ordinary node, whatever its name
            } else if (cn.shape == ColShape::None) {
                sayf(*c.o, "node '%s': collider = '%s' is not hull, mesh, box, sphere, capsule or visual", node_name(nd), shape);
                c.failed = true;
            } else if (!nd.mesh) {
                sayf(*c.o, "node '%s': a collider with no mesh, left out", node_name(nd));
                cn.shape = ColShape::None;
            } else if (!names_value(c, nd, "layer", c.names.layers, get("layer"), &cn.layer) ||
                       !names_value(c, nd, "surface", c.names.surfaces, get("surface"), &cn.surface)) {
                c.failed = true;
            }
        }
    }
}

bool node_drawn(const GltfCook& c, u32 node) { return c.col[node].shape == ColShape::None || c.col[node].shape == ColShape::Visual; }

// The most points a hull is made from: the builder tries every three of them.
constexpr u32 kHullSourcePoints = 1024;

// The collider records, after the nodes: each node found above, its mesh's positions read
// again, plain, into the space of the node it belongs to.
void cook_colliders(GltfCook& c) {
    Array<point3> pts = array_in<point3>(mem_general());
    Array<u32> idx = array_in<u32>(mem_general());
    for (u32 i = 0; i < c.col.len && !c.failed; ++i) {
        const ColNode& cn = c.col[i];
        if (cn.shape == ColShape::None) continue;
        const cgltf_node& nd = c.data->nodes[i];
        bool visual = cn.shape == ColShape::Visual;
        // The mesh's triangles, in its own space.
        pts.clear();
        idx.clear();
        for (cgltf_size p = 0; p < nd.mesh->primitives_count; ++p) {
            const cgltf_primitive& pr = nd.mesh->primitives[p];
            const cgltf_accessor* pos = attr(pr, cgltf_attribute_type_position, 0);
            if (pr.type != cgltf_primitive_type_triangles || !pos || !pos->count) continue;
            u32 base = pts.len;
            for (cgltf_size v = 0; v < pos->count; ++v) {
                f32 f[3] = {0, 0, 0};
                cgltf_accessor_read_float(pos, v, f, 3);
                pts.push(point3{f[0], f[1], f[2]});
            }
            usize n = pr.indices ? pr.indices->count : pos->count;
            for (usize k = 0; k + 2 < n; k += 3)
                for (usize j = 0; j < 3; ++j) {
                    cgltf_size v = pr.indices ? cgltf_accessor_read_index(pr.indices, k + j) : k + j;
                    if (v >= pos->count) { sayf(*c.o, "node '%s': its collider mesh has an index past its vertices", node_name(nd)); c.failed = true; break; }
                    idx.push(base + (u32)v);
                }
        }
        if (c.failed) break;
        if (pts.len < 3 || idx.len < 3) { sayf(*c.o, "node '%s': a collider with no triangles, left out", node_name(nd)); continue; }

        // Its own placement under the node it belongs to; a visual one is its node's own.
        Placement3 at;
        if (!visual) {
            f32 m[16];
            cgltf_node_transform_local(&nd, m);
            at = placement3_decompose(mat4{vec4{m[0], m[1], m[2], m[3]}, vec4{m[4], m[5], m[6], m[7]}, vec4{m[8], m[9], m[10], m[11]}, vec4{m[12], m[13], m[14], m[15]}});
        }
        affine3 xf = affine3_trs(at);
        MokCollider out{};
        out.node = visual ? i : nd.parent ? (u32)(nd.parent - c.data->nodes) : kMokNone;
        out.name = nd.name ? c.w.add_string(nd.name) : kMokNone;
        out.layer = cn.layer;
        out.surface = cn.surface;
        out.rotation[3] = 1.0f;
        aabb3 box = aabb3_empty();
        for (const point3& p : pts) box = aabb3_grow(box, p);
        vec3 scale = vabs(at.scale);
        point3 mid = xf * aabb3_center(box);
        vec3 half = aabb3_extents(box) * scale;
        out.a[0] = out.b[0] = mid.x; out.a[1] = out.b[1] = mid.y; out.a[2] = out.b[2] = mid.z;
        switch (cn.shape) {
        case ColShape::Hull: {
            // Each place once, in the order the mesh has them.
            Array<point3> uniq = array_in<point3>(mem_general());
            for (const point3& p : pts) {
                point3 q = xf * p;
                bool seen = false;
                for (u32 k = 0; k < uniq.len && !seen; ++k) seen = uniq[k] == q;
                if (!seen) uniq.push(q);
                if (uniq.len > kHullSourcePoints) break;
            }
            Hull3Storage hs;
            if (uniq.len > kHullSourcePoints) {
                sayf(*c.o, "node '%s': more than %u points to make a hull of: model the collider with fewer, or say collider = \"mesh\"", node_name(nd), kHullSourcePoints);
                c.failed = true;
            } else if (!hull3_build(uniq.data, uniq.len, &hs)) {
                sayf(*c.o, "node '%s': its points make no hull: flat, or more than %u corners (model it with fewer, split it, or say collider = \"mesh\")", node_name(nd), k_hull3_max_points);
                c.failed = true;
            } else {
                out.shape = (u32)MokColliderShape::Hull;
                out.first_point = c.w.collider_points.len; out.point_count = hs.point_count;
                for (u32 k = 0; k < hs.point_count; ++k) c.w.collider_points.push(hs.points[k]);
                out.first_plane = c.w.collider_planes.len; out.plane_count = hs.plane_count;
                for (u32 k = 0; k < hs.plane_count; ++k) c.w.collider_planes.push(hs.planes[k]);
                out.first_edge = c.w.collider_edges.len / 2; out.edge_count = hs.edge_count;
                for (u32 k = 0; k < hs.edge_count * 2; ++k) c.w.collider_edges.push(hs.edges[k]);
            }
            uniq.free();
            break;
        }
        case ColShape::Mesh:
        case ColShape::Visual:
            out.shape = (u32)MokColliderShape::Mesh;
            out.first_point = c.w.collider_points.len; out.point_count = pts.len;
            for (const point3& p : pts) c.w.collider_points.push(xf * p);
            out.first_index = c.w.collider_indices.len; out.index_count = idx.len;
            for (u32 v : idx) c.w.collider_indices.push(v);
            break;
        case ColShape::Box:
            out.shape = (u32)MokColliderShape::Box;
            out.rotation[0] = at.rotation.x; out.rotation[1] = at.rotation.y; out.rotation[2] = at.rotation.z; out.rotation[3] = at.rotation.w;
            out.half[0] = half.x; out.half[1] = half.y; out.half[2] = half.z;
            break;
        case ColShape::Sphere:
            out.shape = (u32)MokColliderShape::Sphere;
            out.radius = half.x > half.y ? (half.x > half.z ? half.x : half.z) : (half.y > half.z ? half.y : half.z);
            break;
        case ColShape::Capsule: {
            // Along its longest side; as thick as the wider of the other two.
            const f32 h[3] = {half.x, half.y, half.z};
            u32 axis = h[0] >= h[1] ? (h[0] >= h[2] ? 0 : 2) : (h[1] >= h[2] ? 1 : 2);
            f32 r = 0.0f;
            for (u32 k = 0; k < 3; ++k) if (k != axis && h[k] > r) r = h[k];
            f32 reach = h[axis] > r ? h[axis] - r : 0.0f;
            vec3 dir = rotate(at.rotation, axis == 0 ? vec3_x() : axis == 1 ? vec3_y() : vec3_z()) * reach;
            out.shape = (u32)MokColliderShape::Capsule;
            out.radius = r;
            out.a[0] = mid.x - dir.x; out.a[1] = mid.y - dir.y; out.a[2] = mid.z - dir.z;
            out.b[0] = mid.x + dir.x; out.b[1] = mid.y + dir.y; out.b[2] = mid.z + dir.z;
            break;
        }
        case ColShape::None: break;
        }
        if (!c.failed) c.w.colliders.push(out);
    }
    pts.free();
    idx.free();
}

void cook_nodes(GltfCook& c) {
    for (cgltf_size i = 0; i < c.data->nodes_count; ++i) {
        const cgltf_node& nd = c.data->nodes[i];
        MokNode r{};
        r.name = nd.name ? c.w.add_string(nd.name) : kMokNone;
        r.parent = nd.parent ? (u32)(nd.parent - c.data->nodes) : kMokNone;
        r.mesh = nd.mesh && node_drawn(c, (u32)i) ? (u32)(nd.mesh - c.data->meshes) : kMokNone; // a collider is not drawn
        r.extras = nd.extras.data ? c.w.add_string(nd.extras.data) : kMokNone;
        Placement3 p;
        if (nd.has_matrix) {
            const f32* m = nd.matrix;
            mat4 mm{vec4{m[0], m[1], m[2], m[3]}, vec4{m[4], m[5], m[6], m[7]}, vec4{m[8], m[9], m[10], m[11]}, vec4{m[12], m[13], m[14], m[15]}};
            p = placement3_decompose(mm);
        } else {
            if (nd.has_translation) p.position = point3{nd.translation[0], nd.translation[1], nd.translation[2]};
            if (nd.has_rotation) p.rotation = quat{nd.rotation[0], nd.rotation[1], nd.rotation[2], nd.rotation[3]};
            if (nd.has_scale) p.scale = vec3{nd.scale[0], nd.scale[1], nd.scale[2]};
        }
        r.translation[0] = p.position.x; r.translation[1] = p.position.y; r.translation[2] = p.position.z;
        r.rotation[0] = p.rotation.x; r.rotation[1] = p.rotation.y; r.rotation[2] = p.rotation.z; r.rotation[3] = p.rotation.w;
        r.scale[0] = p.scale.x; r.scale[1] = p.scale.y; r.scale[2] = p.scale.z;
        r.skin = nd.skin && r.mesh != kMokNone ? (u32)(nd.skin - c.data->skins) : kMokNone;
        c.w.nodes.push(r);
    }
    const cgltf_scene* scene = c.data->scene ? c.data->scene : c.data->scenes_count ? &c.data->scenes[0] : nullptr;
    if (scene) {
        for (cgltf_size i = 0; i < scene->nodes_count; ++i) c.w.roots.push((u32)(scene->nodes[i] - c.data->nodes));
    } else {
        for (u32 i = 0; i < c.w.nodes.len; ++i) if (c.w.nodes[i].parent == kMokNone) c.w.roots.push(i);
    }
}


// ---- skins and clips (3D slice 4) -------------------------------------------------------------

// The skins: each its joints (nodes) and their inverse binds, identity where glTF gives none.
void cook_skins(GltfCook& c) {
    for (cgltf_size i = 0; i < c.data->skins_count && !c.failed; ++i) {
        const cgltf_skin& sk = c.data->skins[i];
        if (sk.joints_count == 0 || sk.joints_count > kMokMaxJoints) {
            sayf(*c.o, "skin %u: %u joints, where a skin has 1 to %u", (u32)i, (u32)sk.joints_count, kMokMaxJoints);
            c.failed = true;
            return;
        }
        MokSkin r{};
        r.name = sk.name ? c.w.add_string(sk.name) : kMokNone;
        r.first_joint = c.w.skin_joints.len;
        r.joint_count = (u32)sk.joints_count;
        r.skeleton = sk.skeleton ? (u32)(sk.skeleton - c.data->nodes) : kMokNone;
        for (cgltf_size j = 0; j < sk.joints_count; ++j) {
            c.w.skin_joints.push((u32)(sk.joints[j] - c.data->nodes));
            affine3 ib{};
            if (sk.inverse_bind_matrices) {
                f32 m[16];
                cgltf_accessor_read_float(sk.inverse_bind_matrices, j, m, 16);
                ib = affine3_of(mat4{vec4{m[0], m[1], m[2], m[3]}, vec4{m[4], m[5], m[6], m[7]}, vec4{m[8], m[9], m[10], m[11]}, vec4{m[12], m[13], m[14], m[15]}});
            }
            c.w.inverse_binds.push(ib);
        }
        c.w.skins.push(r);
    }
}

// The animations as clips: a track a channel on a node's translation, rotation or scale,
// step or linear, its keys as authored. Rotation keys are made unit, each in the hemisphere
// of the one before. Morph weights, cubic splines and keys before time zero are said and
// left out.
void cook_clips(GltfCook& c) {
    bool said_weights = false, said_cubic = false, said_negative = false;
    for (cgltf_size a = 0; a < c.data->animations_count; ++a) {
        const cgltf_animation& an = c.data->animations[a];
        MokClip clip{};
        char name[32];
        format(name, sizeof name, "clip%u", (u32)a);
        clip.name = c.w.add_string(an.name && an.name[0] ? an.name : name);
        clip.first_track = c.w.tracks.len;
        for (cgltf_size ch = 0; ch < an.channels_count; ++ch) {
            const cgltf_animation_channel& chan = an.channels[ch];
            const cgltf_animation_sampler& smp = *chan.sampler;
            if (!chan.target_node) continue;
            MokTrack t{};
            switch (chan.target_path) {
                case cgltf_animation_path_type_translation: t.channel = (u32)MokChannel::Translation; break;
                case cgltf_animation_path_type_rotation: t.channel = (u32)MokChannel::Rotation; break;
                case cgltf_animation_path_type_scale: t.channel = (u32)MokChannel::Scale; break;
                default:
                    if (!said_weights) sayf(*c.o, "animation %u: morph weights, left out", (u32)a);
                    said_weights = true;
                    continue;
            }
            if (smp.interpolation == cgltf_interpolation_type_cubic_spline) {
                if (!said_cubic) sayf(*c.o, "animation %u: a cubic spline track, left out (step and linear are read)", (u32)a);
                said_cubic = true;
                continue;
            }
            t.interp = smp.interpolation == cgltf_interpolation_type_step ? (u32)MokInterp::Step : (u32)MokInterp::Linear;
            u32 width = t.channel == (u32)MokChannel::Rotation ? 4 : 3;
            u32 keys = (u32)smp.input->count;
            if (!keys || smp.output->count < keys) continue;
            bool negative = false;
            for (u32 k = 0; k < keys; ++k) {
                f32 at = 0.0f;
                cgltf_accessor_read_float(smp.input, k, &at, 1);
                negative = negative || at < 0.0f;
            }
            if (negative) {
                if (!said_negative) sayf(*c.o, "animation %u: keys before time zero, their track left out", (u32)a);
                said_negative = true;
                continue;
            }
            u32 node = (u32)(chan.target_node - c.data->nodes);
            t.node = node;
            t.node_name = c.w.add_string(chan.target_node->name ? chan.target_node->name : "");
            t.first_key = c.w.key_times.len;
            t.key_count = keys;
            t.first_value = c.w.key_values.len;
            f32 last[4] = {0, 0, 0, 0};
            for (u32 k = 0; k < keys; ++k) {
                f32 at = 0.0f, v[4] = {0, 0, 0, 0};
                cgltf_accessor_read_float(smp.input, k, &at, 1);
                cgltf_accessor_read_float(smp.output, k, v, width);
                if (width == 4) {
                    quat q = normalize(quat{v[0], v[1], v[2], v[3]});
                    if (k && q.x * last[0] + q.y * last[1] + q.z * last[2] + q.w * last[3] < 0.0f) q = quat{-q.x, -q.y, -q.z, -q.w};
                    v[0] = q.x; v[1] = q.y; v[2] = q.z; v[3] = q.w;
                    memcpy(last, v, sizeof last);
                }
                c.w.key_times.push(at);
                for (u32 q = 0; q < width; ++q) c.w.key_values.push(v[q]);
                if (at > clip.duration) clip.duration = at;
            }
            c.w.tracks.push(t);
        }
        clip.track_count = c.w.tracks.len - clip.first_track;
        c.w.clips.push(clip);
    }
}

// The glTF cook in its steps, so that the level cooks can stop between them: the file
// parsed and its buffers in; its materials, meshes, nodes and colliders into the writer; the
// .mok written and read back; everything let go.
bool gltf_open(GltfCook& c, const char* in, const char* asset, const char* out_dir, const CookNames& names) {
    c.names = names;
    c.in = in;
    c.asset = asset;
    c.out_dir = out_dir;
    dir_of(asset, c.asset_dir);
    dir_of(in, c.in_dir);
    stem_of(in, c.stem);
    c.w.init(mem_general());
    c.textures.alloc = c.texture_path.alloc = mem_general();
    cgltf_options opts{};
    cgltf_result r = cgltf_parse_file(&opts, in, &c.data);
    if (r != cgltf_result_success) { sayf(*c.o, "not glTF that cgltf reads (cgltf result %d)", (int)r); c.data = nullptr; return false; }
    // What it names beside it: its inputs, so a save of one cooks this again.
    for (cgltf_size i = 0; i < c.data->buffers_count; ++i) use_uri(c, c.data->buffers[i].uri);
    for (cgltf_size i = 0; i < c.data->images_count; ++i) use_uri(c, c.data->images[i].uri);
    r = cgltf_load_buffers(&opts, c.data, in);
    if (r == cgltf_result_success) r = cgltf_validate(c.data);
    if (r != cgltf_result_success) { sayf(*c.o, "its buffers would not load or it is not valid glTF (cgltf result %d)", (int)r); return false; }
    static const char* const known[] = {"KHR_materials_unlit", "KHR_materials_emissive_strength", "KHR_texture_transform", "KHR_lights_punctual", "KHR_mesh_quantization"};
    for (cgltf_size i = 0; i < c.data->extensions_used_count; ++i) {
        bool ok = false;
        for (const char* k : known) ok |= !strcmp(c.data->extensions_used[i], k);
        if (!ok) sayf(*c.o, "extension %s is not read: drawn without it", c.data->extensions_used[i]);
    }
    return true;
}

// `textures`: whether its materials' textures are cooked beside it (a level cook that only
// wants a kit's colliders says no).
bool gltf_build(GltfCook& c, bool textures = true) {
    if (textures) cook_materials(c);
    find_colliders(c);
    for (cgltf_size m = 0; m < c.data->meshes_count && !c.failed && textures; ++m) {
        const cgltf_mesh& mesh = c.data->meshes[m];
        MokMesh mm{};
        mm.name = mesh.name ? c.w.add_string(mesh.name) : kMokNone;
        mm.first_primitive = c.w.primitives.len;
        // A mesh no drawn node uses (a collider's alone, or nobody's) keeps its place and has
        // no primitives. One that no node names at all is drawn as before: a tool may ask for it.
        // Skinned when a node draws it by a skin; then every node that draws it must.
        bool used = false, drawn = false, skinned = false, bare = false;
        for (cgltf_size n = 0; n < c.data->nodes_count; ++n)
            if (c.data->nodes[n].mesh == &mesh) {
                used = true;
                drawn = drawn || node_drawn(c, (u32)n);
                if (node_drawn(c, (u32)n)) { skinned = skinned || c.data->nodes[n].skin; bare = bare || !c.data->nodes[n].skin; }
            }
        if (skinned && bare) { sayf(*c.o, "mesh %u is drawn by a skin and without one: a mesh drawn both ways is not cooked", (u32)m); c.failed = true; }
        for (cgltf_size p = 0; p < mesh.primitives_count && !c.failed && (drawn || !used); ++p) cook_primitive(c, mesh.primitives[p], (u32)m, (u32)p, skinned);
        mm.primitive_count = c.w.primitives.len - mm.first_primitive;
        c.w.meshes.push(mm);
    }
    if (!c.failed && textures) cook_nodes(c);
    if (!c.failed && textures) cook_skins(c);
    if (!c.failed && textures) cook_clips(c);
    if (!c.failed) cook_colliders(c);
    return !c.failed;
}

bool gltf_write_mok(GltfCook& c) {
    Array<u8> out;
    out.alloc = mem_general();
    c.w.write(out);
    const char* why = nullptr;
    if (!check_back(out, true, &why)) { sayf(*c.o, "the cook made a .mok its reader refuses (%s)", why); out.free(); return false; }
    char path[800];
    format(path, sizeof path, "%s/%s.mok", c.out_dir, c.stem.c_str());
    bool wrote = write_bytes(path, out);
    out.free();
    if (!wrote) sayf(*c.o, "cannot write '%s'", path);
    return wrote;
}

void gltf_close(GltfCook& c) {
    if (c.data) cgltf_free(c.data);
    c.data = nullptr;
    c.col.free();
    c.w.free();
    c.textures.free();
    c.texture_path.free();
    c.asset_dir.free();
    c.stem.free();
    c.in_dir.free();
}

} // namespace

i32 cook_gltf(const char* in, const char* asset, const char* out_dir, const CookNames& names, const CookOut& o) {
    GltfCook c{};
    c.o = &o;
    bool ok = gltf_open(c, in, asset, out_dir, names) && gltf_build(c) && gltf_write_mok(c);
    gltf_close(c);
    return ok ? 0 : 1;
}

// ---- levels (3D slice 3) ------------------------------------------------------------------------

namespace {

mat4 node_world(const cgltf_node& nd) {
    f32 m[16];
    cgltf_node_transform_world(&nd, m);
    return mat4{vec4{m[0], m[1], m[2], m[3]}, vec4{m[4], m[5], m[6], m[7]}, vec4{m[8], m[9], m[10], m[11]}, vec4{m[12], m[13], m[14], m[15]}};
}

// One of a model's colliders into a level's static block, its node's space placed by
// `world`. A hull and a box become hulls of their corners where the level has them; a mesh
// its triangles, turned over if the placement mirrors. A sphere or a capsule is no part of
// a static world: false, said with `who`.
bool static_add(Static3Writer& sw, const MokWriter& w, const MokCollider& col, const affine3& world, const char* who, const CookOut& o) {
    if (col.shape == (u32)MokColliderShape::Sphere || col.shape == (u32)MokColliderShape::Capsule) {
        sayf(o, "%s: a sphere or a capsule collider is for a body, not for a level's static world: make it a hull, a box or a mesh, or give its node a class so that the game spawns it", who);
        return false;
    }
    if (col.shape == (u32)MokColliderShape::Mesh) {
        u32 base = sw.vertices.len;
        for (u32 i = 0; i < col.point_count; ++i) sw.add_vertex(world * w.collider_points[col.first_point + i]);
        bool mirrored = determinant(world.m) < 0.0f;
        for (u32 i = 0; i + 2 < col.index_count; i += 3) {
            u32 a = base + w.collider_indices[col.first_index + i], b = base + w.collider_indices[col.first_index + i + 1], c = base + w.collider_indices[col.first_index + i + 2];
            sw.add_triangle(a, mirrored ? c : b, mirrored ? b : c, col.layer, col.surface); // one with no area is left out
        }
        return true;
    }
    point3 pts[k_hull3_max_points];
    u32 n = 0;
    if (col.shape == (u32)MokColliderShape::Hull) {
        for (u32 i = 0; i < col.point_count && n < k_hull3_max_points; ++i) pts[n++] = world * w.collider_points[col.first_point + i];
    } else {
        quat r{col.rotation[0], col.rotation[1], col.rotation[2], col.rotation[3]};
        for (u32 i = 0; i < 8; ++i) {
            vec3 corner{i & 1 ? col.half[0] : -col.half[0], i & 2 ? col.half[1] : -col.half[1], i & 4 ? col.half[2] : -col.half[2]};
            pts[n++] = world * (point3{col.a[0], col.a[1], col.a[2]} + rotate(r, corner));
        }
    }
    Hull3Storage hs;
    if (!hull3_build(pts, n, &hs)) { sayf(o, "%s: its collider is flat where the level has it (a scale of zero?)", who); return false; }
    hull3 h = hull3_of(hs);
    return sw.add_hull(h, Placement3{}, col.layer, col.surface);
}

void put3(f32* d, vec3 v) { d[0] = v.x; d[1] = v.y; d[2] = v.z; }
void put_placement(const Placement3& p, f32* t, f32* r, f32* s) {
    put3(t, as_vec(p.position));
    r[0] = p.rotation.x; r[1] = p.rotation.y; r[2] = p.rotation.z; r[3] = p.rotation.w;
    if (s) put3(s, p.scale);
}

// "#rrggbb" or "#aarrggbb" as 0xAARRGGBB. False for anything else.
bool parse_color(const char* text, u32* out) {
    if (text[0] != '#') return false;
    usize n = strlen(text + 1);
    if (n != 6 && n != 8) return false;
    u32 v = 0;
    for (usize i = 0; i < n; ++i) {
        char ch = text[1 + i];
        u32 d = ch >= '0' && ch <= '9' ? (u32)(ch - '0') : ch >= 'a' && ch <= 'f' ? (u32)(ch - 'a' + 10) : ch >= 'A' && ch <= 'F' ? (u32)(ch - 'A' + 10) : 16;
        if (d == 16) return false;
        v = v << 4 | d;
    }
    *out = n == 6 ? 0xFF000000u | v : v;
    return true;
}

// An object's scalar members as properties, but for those named in `skip`; what is nested
// is said (with `who`) and dropped. Returns how many it added.
u32 props_from_json(LokWriter& lw, const char* json, const char* const* skip, u32 skips, const char* who, const CookOut& o) {
    if (!json) return 0;
    MemScope scope;
    JsonDoc doc;
    if (!json_parse(json, strlen(json), mem_scratch(), doc) || doc.root().type != JsonType::Object) return 0;
    u32 n = 0;
    for (const JsonValue* m = json_first(doc, doc.root()); m; m = json_next(doc, *m)) {
        bool skipped = false;
        for (u32 i = 0; i < skips; ++i) skipped = skipped || !strcmp(m->key, skip[i]);
        if (skipped) continue;
        LokProp p{};
        if (m->type == JsonType::String) {
            u32 rgba = 0;
            const char* text = json_string(m, "");
            if (parse_color(text, &rgba)) { p.type = (u32)LokPropType::Color; p.value = rgba; }
            else { p.type = (u32)LokPropType::String; p.value = lw.add_string(text); }
        } else if (m->type == JsonType::Bool) {
            p.type = (u32)LokPropType::Bool;
            p.value = json_bool(m, false);
        } else if (m->type == JsonType::Number) {
            f64 v = json_number(m, 0.0);
            if (v == (f64)(i32)v) { p.type = (u32)LokPropType::Int; p.value = (u32)(i32)v; }
            else { p.type = (u32)LokPropType::Float; p.value = math_bits::of((f32)v); }
        } else {
            if (m->type != JsonType::Null) sayf(o, "%s: its property '%s' is not a single value: left out", who, m->key);
            continue;
        }
        p.key = lw.add_string(m->key);
        lw.props.push(p);
        ++n;
    }
    return n;
}

LokAgent agent_of(const CookLevel& level) {
    LokAgent a;
    a.radius = level.agent_radius; a.height = level.agent_height; a.step_height = level.agent_step;
    a.slope_limit = level.agent_slope * (KV_PI / 180.0f);
    return a;
}

// The level's navmesh, baked from its static world and written as <stem>.nok; a level with
// nowhere to walk has none, which is said and is no failure. `surfaces` may name "nowalk".
bool nok_bake_write(const Static3Writer& sw, const CookLevel& level, const char* out_dir, const char* stem, const CookOut& o) {
    u32 nowalk = 0;
    bool has = names_find(level.names.surfaces, "nowalk", 6, &nowalk);
    Array<u8> nok;
    nok.alloc = mem_general();
    char why[200];
    if (!nav_bake(sw, agent_of(level), has ? &nowalk : nullptr, nok, why, sizeof why)) {
        sayf(o, "no navmesh: %s", why);
        nok.free();
        return true;
    }
    char path[800];
    format(path, sizeof path, "%s/%s.nok", out_dir, stem);
    bool wrote = write_bytes(path, nok);
    nok.free();
    if (!wrote) sayf(o, "cannot write '%s'", path);
    return wrote;
}

// The .lok, checked by its own reader and written as <stem>.lok.
bool lok_write(LokWriter& lw, const char* out_dir, const char* stem, const CookOut& o) {
    Array<u8> out;
    out.alloc = mem_general();
    lw.write(out);
    u8* copy = (u8*)alloc_in(mem_general(), out.len ? out.len : 16, 16);
    LokView v;
    const char* why = "no memory to read it back";
    bool ok = copy != nullptr;
    if (ok) {
        memcpy(copy, out.data, out.len);
        ok = lok_read(copy, out.len, &v, &why);
        free_in(mem_general(), copy, out.len ? out.len : 16);
    }
    if (!ok) { sayf(o, "the cook made a .lok its reader refuses (%s)", why); out.free(); return false; }
    char path[800];
    format(path, sizeof path, "%s/%s.lok", out_dir, stem);
    bool wrote = write_bytes(path, out);
    out.free();
    if (!wrote) sayf(o, "cannot write '%s'", path);
    return wrote;
}

// Whether a node says it is an entity: a `class` among its custom properties.
bool node_class(const cgltf_node& nd, char* out, usize cap) {
    if (!nd.extras.data) return false;
    MemScope scope;
    JsonDoc doc;
    if (!json_parse(nd.extras.data, strlen(nd.extras.data), mem_scratch(), doc)) return false;
    const char* cls = json_string(json_get(doc, doc.root(), "class"), nullptr);
    if (!cls || !*cls) return false;
    format(out, cap, "%s", cls);
    return true;
}

} // namespace

i32 cook_level(const char* in, const char* asset, const char* out_dir, const CookLevel& level, const CookOut& o) {
    GltfCook c{};
    c.o = &o;
    if (!(gltf_open(c, in, asset, out_dir, level.names) && gltf_build(c) && gltf_write_mok(c))) { gltf_close(c); return 1; }
    LokWriter lw;
    lw.init(mem_general());
    lw.agent = agent_of(level);
    char model_path[800];
    format(model_path, sizeof model_path, "%s%s%s.mok", c.asset_dir.c_str(), c.asset_dir.empty() ? "" : "/", c.stem.c_str());
    u32 model = lw.add_model(model_path);

    // Which nodes are entities, and which are under one: those are the game's to make.
    u32 count = (u32)c.data->nodes_count;
    Array<u8> entity = array_in<u8>(mem_general()), under = array_in<u8>(mem_general());
    entity.resize_fill(count, 0);
    under.resize_fill(count, 0);
    char cls[128];
    for (u32 i = 0; i < count; ++i) entity[i] = node_class(c.data->nodes[i], cls, sizeof cls);
    for (u32 i = 0; i < count; ++i)
        for (const cgltf_node* p = &c.data->nodes[i]; p; p = p->parent) under[i] = under[i] || entity[(u32)(p - c.data->nodes)];

    // The level's own properties: the scene's.
    const cgltf_scene* scene = c.data->scene ? c.data->scene : c.data->scenes_count ? &c.data->scenes[0] : nullptr;
    lw.first_prop = lw.props.len;
    lw.prop_count = scene ? props_from_json(lw, scene->extras.data, nullptr, 0, "the scene", o) : 0;

    bool ok = true;
    for (u32 i = 0; i < count; ++i) {
        const cgltf_node& nd = c.data->nodes[i];
        mat4 world = node_world(nd);
        Placement3 at = placement3_decompose(world);
        if (entity[i]) {
            node_class(nd, cls, sizeof cls);
            LokEntity e{};
            e.name = nd.name ? lw.add_string(nd.name) : kLokNone;
            e.cls = lw.add_string(cls);
            // With a mesh, its bounds are the entity's box: a trigger modeled as a cube.
            if (nd.mesh) {
                aabb3 box = aabb3_empty();
                for (cgltf_size p = 0; p < nd.mesh->primitives_count; ++p) {
                    const cgltf_accessor* pos = attr(nd.mesh->primitives[p], cgltf_attribute_type_position, 0);
                    for (cgltf_size v = 0; pos && v < pos->count; ++v) {
                        f32 f[3] = {0, 0, 0};
                        cgltf_accessor_read_float(pos, v, f, 3);
                        box = aabb3_grow(box, point3{f[0], f[1], f[2]});
                    }
                }
                if (aabb3_valid(box)) {
                    at.position = affine3_of(world) * aabb3_center(box);
                    put3(e.size, aabb3_extents(box) * 2.0f * vabs(at.scale));
                }
            }
            put_placement(at, e.translation, e.rotation, nullptr);
            static const char* const skip[] = {"class", "collider", "layer", "surface"};
            e.first_prop = lw.props.len;
            e.prop_count = props_from_json(lw, nd.extras.data, skip, 4, node_name(nd), o);
            lw.entities.push(e);
        }
        if (under[i]) continue;
        if (nd.mesh && node_drawn(c, i) && c.w.meshes[(u32)(nd.mesh - c.data->meshes)].primitive_count) {
            LokPiece pc{};
            pc.model = model;
            pc.node = i;
            put_placement(at, pc.translation, pc.rotation, pc.scale);
            lw.pieces.push(pc);
        }
        if (nd.light) {
            if (nd.light->type != cgltf_light_type_point) sayf(o, "node '%s': a light that is not a point light, left out (a level's sun is the game's)", node_name(nd));
            else {
                LokLight l{};
                put3(l.position, as_vec(at.position));
                l.color[0] = nd.light->color[0]; l.color[1] = nd.light->color[1]; l.color[2] = nd.light->color[2];
                l.candela = nd.light->intensity;
                l.range = nd.light->range;
                lw.lights.push(l);
            }
        }
    }
    // The static world: every collider whose node is not an entity's.
    Static3Writer sw;
    sw.init(mem_general());
    for (const MokCollider& col : c.w.colliders) {
        if (col.node != kMokNone && under[col.node]) continue;
        affine3 world = col.node != kMokNone ? affine3_of(node_world(c.data->nodes[col.node])) : affine3{};
        char who[200];
        format(who, sizeof who, "node '%s'", col.name != kMokNone ? c.w.strings.data + col.name : "(unnamed)");
        ok = static_add(sw, c.w, col, world, who, o) && ok;
    }
    sw.write(lw.static_block);
    ok = ok && nok_bake_write(sw, level, out_dir, c.stem.c_str(), o);
    sw.free();
    ok = ok && lok_write(lw, out_dir, c.stem.c_str(), o);
    entity.free();
    under.free();
    lw.free();
    gltf_close(c);
    return ok ? 0 : 1;
}

// ---- a Tiled map and a kit ---------------------------------------------------------------------

namespace {

// A kit a map names: its glTF read for its nodes and colliders (nothing drawn is cooked
// here: the kit's own step does that), and its model's place in the level.
struct Kit {
    char     asset[400];
    GltfCook cook;
    u32      model;
};

u32 linear_to_srgb8(f32 c) {
    c = c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
    f32 s = c <= 0.0031308f ? 12.92f * c : 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
    return (u32)(s * 255.0f + 0.5f);
}

// A Tiled object's or map's properties as the level's, but for those named in `skip`.
u32 props_from_map(LokWriter& lw, const TilemapAsset& m, MapRange range, const char* const* skip, u32 skips) {
    u32 n = 0;
    for (u32 i = 0; i < range.count; ++i) {
        const MapProperty& mp = m.props[range.first + i];
        bool skipped = false;
        for (u32 k = 0; k < skips; ++k) skipped = skipped || !strcmp(mp.name, skip[k]);
        if (skipped) continue;
        LokProp p{};
        switch (mp.type) {
        case MapPropType::String:
        case MapPropType::File: p.type = (u32)LokPropType::String; p.value = lw.add_string(mp.str); break;
        case MapPropType::Int:
        case MapPropType::Object: p.type = (u32)LokPropType::Int; p.value = (u32)(i32)mp.num; break;
        case MapPropType::Float: p.type = (u32)LokPropType::Float; p.value = math_bits::of((f32)mp.num); break;
        case MapPropType::Bool: p.type = (u32)LokPropType::Bool; p.value = mp.num != 0.0; break;
        case MapPropType::Color:
            p.type = (u32)LokPropType::Color;
            p.value = (u32)(mp.col.a * 255.0f + 0.5f) << 24 | linear_to_srgb8(mp.col.r) << 16 | linear_to_srgb8(mp.col.g) << 8 | linear_to_srgb8(mp.col.b);
            break;
        }
        p.key = lw.add_string(mp.name);
        lw.props.push(p);
        ++n;
    }
    return n;
}

f32 map_number(const TilemapAsset& m, MapRange props, const char* name, f32 fallback) {
    const MapProperty* p = tilemap_property(m, props, name);
    return p && (p->type == MapPropType::Float || p->type == MapPropType::Int) ? (f32)p->num : fallback;
}

// Tiled's three flip bits as quarter turns clockwise seen from above. False for the four of
// the eight that mirror.
bool flips_to_turns(u32 gid, u32* turns) {
    bool h = gid & KV_TILE_FLIP_H, v = gid & KV_TILE_FLIP_V, d = gid & KV_TILE_FLIP_D;
    if (!h && !v && !d) { *turns = 0; return true; }
    if (h && !v && d) { *turns = 1; return true; }
    if (h && v && !d) { *turns = 2; return true; }
    if (!h && v && d) { *turns = 3; return true; }
    return false;
}

} // namespace

i32 cook_level3(const char* in, const char* asset, const char* out_dir, const CookLevel& level, const CookOut& o) {
    MemScope scope; // the parsed map and its tilesets
    LocalPath stem, in_dir;
    stem_of(in, stem);
    dir_of(in, in_dir);
    // Where the root's files are on disk: this file's path less its path in the root.
    const char* slash = strchr(asset, '/');
    const char* rel = slash ? slash + 1 : asset;
    usize in_len = strlen(in), rel_len = strlen(rel), root_len = slash ? (usize)(slash - asset) : 0;
    if (in_len < rel_len || strcmp(in + in_len - rel_len, rel)) { sayf(o, "cannot tell the root's folder from '%s' and '%s'", in, asset); return 1; }
    char root_disk[800];
    format(root_disk, sizeof root_disk, "%.*s", (int)(in_len - rel_len), in);
    // An asset path of this root as a path on disk; false for one of another root.
    auto disk_of = [&](const char* asset_path, char* out, usize cap) {
        if (strncmp(asset_path, asset, root_len) || asset_path[root_len] != '/') return false;
        format(out, cap, "%s%s", root_disk, asset_path + root_len + 1);
        return true;
    };

    // The map's own arena: the parser takes scratch for itself and lets it go, so what it
    // keeps cannot be there. Everything from here on leaves through `done`.
    Arena map_arena;
    if (!arena_create(map_arena, (usize)256 << 20, "goldberg.level3", mem_general()->tag)) { sayf(o, "no memory for the map"); return 1; }
    Allocator* map_alloc = &map_arena.a;
    struct Done { Arena& a; ~Done() { arena_destroy(a); } } done{map_arena};
    // The files' text stays for as long as the map does: what is parsed points into it.
    IoBytes text;
    if (!io_read_file(in, &text, mem_scratch())) { sayf(o, "cannot read it"); return 1; }
    TilemapAsset m;
    char why[200];
    if (!tilemap_parse_map((const char*)text.data, text.size, asset, map_alloc, m, why, sizeof why)) { sayf(o, "not a Tiled map this reads: %s", why); return 1; }
    // Its external tilesets, each an input. Where each tileset's own file is, for what its
    // tiles name beside it: the map itself, for one the map holds.
    constexpr u32 kTilesets = 32;
    char (*tileset_file)[400] = (char (*)[400])alloc_in(mem_scratch(), kTilesets * 400, 1);
    if (!tileset_file) { sayf(o, "no memory for the tilesets' names"); return 1; }
    if (m.tileset_count > kTilesets) { sayf(o, "more than %u tilesets", kTilesets); return 1; }
    for (u32 i = 0; i < m.tileset_count; ++i) {
        format(tileset_file[i], 400, "%s", m.tilesets[i].image ? asset : m.tilesets[i].name);
        if (m.tilesets[i].image) continue;
        char tsj[400], disk[900];
        format(tsj, sizeof tsj, "%s", m.tilesets[i].name);
        if (!disk_of(tsj, disk, sizeof disk)) { sayf(o, "tileset '%s' is in another root than the map: a map and its kits share a root", tsj); return 1; }
        if (o.use) o.use(o.user, tsj);
        IoBytes ts;
        if (!io_read_file(disk, &ts, mem_scratch())) { sayf(o, "cannot read tileset '%s'", tsj); return 1; }
        if (!tilemap_parse_tileset((const char*)ts.data, ts.size, tsj, map_alloc, m, i, why, sizeof why)) { sayf(o, "tileset '%s': %s", tsj, why); return 1; }
    }

    LokWriter lw;
    lw.init(mem_general());
    lw.agent = agent_of(level);
    Static3Writer sw;
    sw.init(mem_general());
    Array<Kit*> kits = array_in<Kit*>(mem_general());
    bool ok = true;
    f32 cell = map_number(m, m.map_props, "cell", 2.0f);
    if (!(cell > 0.0f)) { sayf(o, "the map's `cell` is %g: a tile's size in meters, more than 0", (f64)cell); ok = false; cell = 2.0f; }
    f32 per_pixel = m.tile_w ? cell / (f32)m.tile_w : 0.0f; // meters a Tiled pixel

    // The kit a tile names, read once; null, said, when it cannot be.
    auto kit_of = [&](const char* kit_asset) -> Kit* {
        for (Kit* k : kits)
            if (!strcmp(k->asset, kit_asset)) return k;
        char disk[900];
        if (!disk_of(kit_asset, disk, sizeof disk)) { sayf(o, "kit '%s' is in another root than the map: a map and its kits share a root", kit_asset); return nullptr; }
        Kit* k = mem_push<Kit>();
        if (!k) { sayf(o, "kit '%s': no memory", kit_asset); return nullptr; }
        k->cook.o = &o;
        format(k->asset, sizeof k->asset, "%s", kit_asset);
        kits.push(k);
        if (o.use) o.use(o.user, kit_asset);
        if (!(gltf_open(k->cook, disk, k->asset, out_dir, level.names) && gltf_build(k->cook, false))) { sayf(o, "kit '%s' would not read", kit_asset); k->asset[0] = 0; return nullptr; }
        char model_path[800];
        format(model_path, sizeof model_path, "%s%s%s.mok", k->cook.asset_dir.c_str(), k->cook.asset_dir.empty() ? "" : "/", k->cook.stem.c_str());
        k->model = lw.add_model(model_path);
        return k;
    };

    // One piece of a kit placed: the tile's node and what is under it, drawn and solid.
    auto place = [&](u32 gid, const Placement3& at, const char* where) {
        u32 turns = 0;
        if (!flips_to_turns(gid, &turns)) { sayf(o, "%s: flipped so that it mirrors; a mirrored piece is another piece (model it, or turn this one)", where); return false; }
        u32 id = gid & KV_TILE_GID_MASK;
        const MapProperty* model = tilemap_tile_property(m, id, "model");
        const MapProperty* node = tilemap_tile_property(m, id, "node");
        u32 local = 0;
        const MapTileset* ts = tilemap_tileset_of(m, id, &local);
        if (!model || !node || !ts) { sayf(o, "%s: its tile has no `model` and `node`: not a kit's tile (viewer3 --tileset makes a kit's tileset)", where); return false; }
        // The kit's path is from the tileset's file.
        PathBuf kit_path;
        bool resolved = tilemap_resolve(tileset_file[(u32)(ts - m.tilesets)], model->str, kit_path);
        Kit* kit = resolved ? kit_of(kit_path.c_str()) : nullptr;
        if (!resolved) sayf(o, "%s: its tile's model '%s' is outside the root", where, model->str);
        kit_path.free();
        if (!kit) return false;
        GltfCook& c = kit->cook;
        const cgltf_scene* scene = c.data->scene ? c.data->scene : c.data->scenes_count ? &c.data->scenes[0] : nullptr;
        const cgltf_node* top = nullptr;
        for (cgltf_size i = 0; scene && i < scene->nodes_count && !top; ++i)
            if (scene->nodes[i]->name && !strcmp(scene->nodes[i]->name, node->str)) top = scene->nodes[i];
        if (!top) { sayf(o, "%s: kit '%s' has no piece '%s' (a piece is a top-level node)", where, kit->asset, node->str); return false; }
        // Turned by the tile's quarter turns (clockwise from above is against +y's own way),
        // then placed; the piece is taken from where it sits in the kit's scene.
        Placement3 turned = at;
        turned.rotation = normalize(at.rotation * quat_axis_angle(vec3_y(), -(f32)turns * KV_PI * 0.5f));
        mat4 top_world = node_world(*top);
        affine3 cell_xf = affine3_trs(turned) * affine3{mat3{}, -xyz(top_world.w)};
        bool fine = true;
        for (cgltf_size i = 0; i < c.data->nodes_count; ++i) {
            const cgltf_node& nd = c.data->nodes[i];
            bool under = false;
            for (const cgltf_node* p = &nd; p && !under; p = p->parent) under = p == top;
            if (!under) continue;
            affine3 world = cell_xf * affine3_of(node_world(nd));
            if (nd.mesh && node_drawn(c, (u32)i)) {
                LokPiece pc{};
                pc.model = kit->model;
                pc.node = (u32)i;
                put_placement(placement3_decompose(mat4_of(world)), pc.translation, pc.rotation, pc.scale);
                lw.pieces.push(pc);
            }
            for (const MokCollider& col : c.w.colliders) {
                if (col.node != (u32)i) continue;
                char who[300];
                format(who, sizeof who, "kit '%s', node '%s'", kit->asset, col.name != kMokNone ? c.w.strings.data + col.name : "(unnamed)");
                fine = static_add(sw, c.w, col, world, who, o) && fine;
            }
        }
        return fine;
    };

    lw.first_prop = lw.props.len;
    static const char* const map_skip[] = {"cell"};
    lw.prop_count = props_from_map(lw, m, m.map_props, map_skip, 1);
    u32 failed_places = 0;
    for (u32 li = 0; li < m.layer_count; ++li) {
        const MapLayer& layer = m.layers[li];
        f32 y = map_number(m, layer.props, "y", 0.0f);
        if (layer.kind == MapLayerKind::Tiles) {
            for (u32 cz = 0; cz < layer.height; ++cz)
                for (u32 cx = 0; cx < layer.width; ++cx) {
                    u32 gid = layer.gids[cz * layer.width + cx];
                    if (!(gid & KV_TILE_GID_MASK)) continue;
                    char where[200];
                    format(where, sizeof where, "layer '%s', cell (%u, %u)", layer.name, cx, cz);
                    bool placed = place(gid, placement3_at(point3{((f32)cx + 0.5f) * cell, y, ((f32)cz + 0.5f) * cell}), where);
                    // One reason a kind of mistake is enough: a map of a mirrored tile says so once a cell, up to a few.
                    if (!placed && ++failed_places >= 8) { sayf(o, "(and more: stopping at eight)"); break; }
                    ok = ok && placed;
                }
            continue;
        }
        if (layer.kind != MapLayerKind::Objects) continue;
        for (u32 oi = 0; oi < layer.objects.count; ++oi) {
            const MapObject& ob = m.objects[layer.objects.first + oi];
            char where[200];
            format(where, sizeof where, "layer '%s', object %u%s%s%s", layer.name, ob.id, ob.name[0] ? " '" : "", ob.name, ob.name[0] ? "'" : "");
            // Tiled turns clockwise in degrees, about the object's own corner: +y's way is the other.
            f32 turn = -ob.rotation * (KV_PI / 180.0f);
            quat rot = quat_axis_angle(vec3_y(), turn);
            if (ob.gid) {
                // A tile object's corner is its bottom left: its middle is half its size right and up of that.
                vec3 mid = rotate(rot, vec3{ob.width * 0.5f * per_pixel, 0.0f, -ob.height * 0.5f * per_pixel});
                ok = place(ob.gid, placement3_at(point3{ob.x * per_pixel, y, ob.y * per_pixel} + mid, rot), where) && ok;
                continue;
            }
            if (!ob.cls[0] || ob.ellipse) continue; // a shape of no class is a note of the mapper's
            f32 tall = ob.point ? 0.0f : map_number(m, ob.props, "height", 2.0f);
            // A rectangle's corner is its top left.
            vec3 mid = ob.point ? vec3{} : rotate(rot, vec3{ob.width * 0.5f * per_pixel, 0.0f, ob.height * 0.5f * per_pixel});
            point3 at = point3{ob.x * per_pixel, y + tall * 0.5f, ob.y * per_pixel} + mid;
            if (!strcmp(ob.cls, "light")) {
                LokLight l{};
                put3(l.position, as_vec(at) + vec3{0.0f, map_number(m, ob.props, "y", 2.0f) - tall * 0.5f, 0.0f});
                const MapProperty* tint = tilemap_property(m, ob.props, "color");
                color cl = tint && tint->type == MapPropType::Color ? tint->col : color_white();
                l.color[0] = cl.r; l.color[1] = cl.g; l.color[2] = cl.b;
                l.candela = map_number(m, ob.props, "candela", 100.0f);
                l.range = map_number(m, ob.props, "range", 0.0f);
                lw.lights.push(l);
                continue;
            }
            LokEntity e{};
            e.name = ob.name[0] ? lw.add_string(ob.name) : kLokNone;
            e.cls = lw.add_string(ob.cls);
            put_placement(placement3_at(at, rot), e.translation, e.rotation, nullptr);
            if (!ob.point) put3(e.size, vec3{ob.width * per_pixel, tall, ob.height * per_pixel});
            e.first_prop = lw.props.len;
            e.prop_count = props_from_map(lw, m, ob.props, nullptr, 0);
            lw.entities.push(e);
        }
    }
    sw.write(lw.static_block);
    ok = ok && nok_bake_write(sw, level, out_dir, stem.c_str(), o);
    sw.free();
    ok = ok && lok_write(lw, out_dir, stem.c_str(), o);
    for (Kit* k : kits) {
        gltf_close(k->cook);
        mem_free(k);
    }
    kits.free();
    lw.free();
    return ok ? 0 : 1;
}

i32 cook_ktex(const char* in, const char* out_dir, const char* slot, bool mips, const CookOut& o) {
    bool data = slot && !strcmp(slot, "data");
    if (slot && *slot && !data && strcmp(slot, "color")) { sayf(o, "slot \"%s\" is not color or data", slot); return 1; }
    IoBytes file;
    if (!io_read_file(in, &file)) { sayf(o, "cannot read the source"); return 1; }
    PngImage img;
    bool ok = decode_image(file.data, file.size, "the image", img, o);
    file.free();
    if (!ok) return 1;
    Array<u8> out;
    out.alloc = mem_general();
    ktex_make(img.rgba, img.width, img.height, data ? KtexFormat::RGBA8_UNORM : KtexFormat::RGBA8_SRGB, mips, out);
    free_in(mem_general(), img.rgba, (usize)img.width * img.height * 4);
    LocalPath stem;
    stem_of(in, stem);
    char path[800];
    format(path, sizeof path, "%s/%s.ktex", out_dir, stem.c_str());
    bool wrote = write_bytes(path, out);
    out.free();
    if (!wrote) { sayf(o, "cannot write '%s'", path); return 1; }
    return 0;
}

i32 cook_blend(const char* in, const char* asset, const char* out_dir, const char* blender, const char* script, const CookNames& names, const CookOut& o) {
    LocalPath stem;
    stem_of(in, stem);
    char tmp_dir[800], glb[900];
    format(tmp_dir, sizeof tmp_dir, "%s/.blend", out_dir);
    io_make_dirs(tmp_dir);
    format(glb, sizeof glb, "%s/%s.glb", tmp_dir, stem.c_str());
    const char* argv[] = {blender, "-b", "--factory-startup", in, "--python", script, "--", glb};
    Process p;
    ProcessDesc d;
    d.argv = Span<const char* const>(argv, 8);
    if (!p.spawn(d)) { sayf(o, "Blender would not start (%s): set BLENDER to its program, or put blender on PATH", p.error); return 1; }
    Array<char> err;
    err.alloc = mem_general();
    char buf[4096];
    for (;;) {
        bool live = p.running();
        i32 a = p.read_out(buf, sizeof buf);
        i32 b = p.read_err(buf, sizeof buf);
        if (b > 0) { memcpy(err.push_n(b), buf, (usize)b); if (err.len > 8000) { memmove(err.data, err.data + err.len - 4000, 4000); err.len = 4000; } }
        if (!live && a < 0 && b < 0) break;
        if (a <= 0 && b <= 0) p.wait(0.05);
    }
    i32 code = p.code;
    p.close();
    if (code != 0 || !io_is_file(glb)) {
        err.push(0);
        sayf(o, "Blender's export failed (exit %d)%s%s", code, err.len > 1 ? ": " : "", err.len > 1 ? err.data : "");
        err.free();
        io_remove_tree(tmp_dir);
        return 1;
    }
    err.free();
    // The .glb as if it were the source: its textures land beside the .mok, named by the .blend.
    i32 r = cook_gltf(glb, asset, out_dir, names, o);
    io_remove_tree(tmp_dir);
    return r;
}

bool cook_image_ktex(const u8* data, usize size, const char* what, bool color, Array<u8>& out, const CookOut& o) {
    PngImage img;
    if (!decode_image(data, size, what, img, o)) return false;
    ktex_make(img.rgba, img.width, img.height, color ? KtexFormat::RGBA8_SRGB : KtexFormat::RGBA8_UNORM, true, out);
    free_in(mem_general(), img.rgba, (usize)img.width * img.height * 4);
    return true;
}

bool cook_image_rgba(const u8* data, usize size, const char* what, u32* w, u32* h, Array<u8>& out, const CookOut& o) {
    PngImage img;
    if (!decode_image(data, size, what, img, o)) return false;
    usize n = (usize)img.width * img.height * 4;
    memcpy(out.push_n(n), img.rgba, n);
    *w = img.width;
    *h = img.height;
    free_in(mem_general(), img.rgba, n);
    return true;
}

bool cook_write_file(const char* path, const Array<u8>& bytes) { return write_bytes(path, bytes); }

} // namespace kv
