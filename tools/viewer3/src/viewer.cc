// viewer3: the model viewer (docs/PRDs/3D-Slice-2-PRD.md, "The model viewer").
//
// Given a source (.blend, .gltf, .glb) it runs `goldberg watch` on the source's folder, cooking
// into a work tree of its own (beside the build's bin, under viewer3/), mounts the root's output
// at /assets/view, and loads the cooked .mok once it is there; then it looks at the .mok and its
// textures four times a second and reloads what the cook wrote again, so a save in Blender is
// on screen a few seconds later. Given a .mok it mounts the .mok's folder and loads it; given
// --asset PATH, a model in its own tree. The model is spawned at the origin and spawned again
// each time it is built anew.
//
// Around it: an orbit camera on the model's bounds (drag, wheel, F), the studio's light (a sky
// and ground ambient, a sun, up to four point lights on a ring), fog, the gradient sky, the
// tonemap, exposure, MSAA, and the debug views (View3::debug), all from the Krome panel; the
// model's statistics, node tree and materials read from the .mok. F12 writes a screenshot;
// --shot FILE renders the model under the panel's first settings and exits.
#include "korvid/viewer3/module.h"
#include "korvid/anim3/anim3.h"
#include "korvid/asset/reload.h"
#include "korvid/camera3/camera3.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/hash.h"
#include "korvid/core/json.h"
#include "korvid/core/kbor.h"
#include "korvid/core/log.h"
#include "korvid/core/path.h"
#include "korvid/core/time.h"
#include "korvid/debug3/debug3.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/image/png.h"
#include "korvid/image/ppm.h"
#include "korvid/krome/krome.h"
#include "korvid/light3/light3.h"
#include "korvid/math/math3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/scene/parent.h"
#include "korvid/model3/model3.h"
#include "korvid/particle3/module.h"
#include "korvid/mok/mok.h"
#include "korvid/platform/io.h"
#include "korvid/platform/paths.h"
#include "korvid/platform/process.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform_hid/input.h"
#include "korvid/platform_hid/module.h"
#include "korvid/render/renderer.h"
#include "korvid/scene3/transform3.h"
#include <stdlib.h>
#include <string.h>

namespace kv {

const char* g_viewer3_source = nullptr; // main.cc: the command line's source, if any

namespace {

constexpr u32 kPoints = 4;
constexpr u32 kWatched = 64;    // files of the model looked at for a new cook

// A cooked file of the model, looked at through the I/O queue: its time (0: not there yet),
// its size, the stat on its way.
struct Watched { PathBuf disk, asset; i64 mtime = 0; u64 size = 0; Handle stat; };

struct Viewer {
    // What is shown, and where its cooked files are.
    PathBuf   asset;            // the .mok's asset path
    PathBuf   disk_root;        // the folder its asset paths are under on disk (the mount's)
    PathBuf   asset_root;       // ... and under /assets ("view/", or "" for the program's own tree)
    PathBuf   title;
    // The watch.
    Process   watch;
    bool      watching = false;
    char      cook_line[200] = {};
    Array<char> out_tail;       // the watch's output not yet a line
    // The model.
    Handle    model;
    bool      loading = false;
    u32       spawned = ~0u;    // the generation spawned
    Handle    root;
    Watched   files[kWatched];
    u32       file_count = 0;
    f64       next_look = 0.0;
    Handle    mok_read;         // the .mok's bytes on their way, for the panel
    // The panel.
    Name      screen;
    char      sent_status[256] = {}, sent_tex[64] = {};
    u32       textures = 0;
    // The camera.
    point3    target;
    f32       radius = 1.0f, yaw = 0.6f, pitch = 0.35f, distance = 3.0f;
    bool      framed = false, dragging = false, f_was = false, f12_was = false;
    f32       mx = 0.0f, my = 0.0f, wheel_seen = 0.0f;
    Handle    points[kPoints];
    f32       spin = 0.0f;
    u32       shots = 0;
    // --tileset: the kit's pieces laid out under a camera looking down, a picture, a .tsj.
    bool      tileset = false;
    f32       cell = 2.0f;        // a tile's size in meters (--cell)
    u32       ts_stage = 0, ts_wait = 0, ts_count = 0;
    PathBuf   src_dir, src_file, src_stem;
    Array<Name> ts_names;
    // The model's clips (3D slice 4): which plays, paused or not; the keys' last states.
    u32       clip = kAnim3None;
    bool      paused = false;
    const char* clip_name = nullptr; // --clip: the clip shown first, by name
    f32       clip_time = -1.0f;      // --clip-time: held at this time, paused (for --shot)
    bool      key_was[6] = {};
    char      sent_clip[160] = {};
    // --shot
    const char* shot = nullptr;
    u32       shot_wait = 0;
    bool      shot_taken = false;
    // An effect (3D slice 5): an .efkefc cooked by the watch, or an .eok; played from a row at
    // the origin. R starts it over; Space stops and starts its emission.
    bool      effect_mode = false;
    bool      effect_look = false; // the panel set as Effekseer's editor looks: no sky, no tonemap (its colors are added as they are)
    Handle    effect, effect_row;
    bool      fx_playing = true, r_was = false, space_was = false;
    u32       fx_frames = 0, fx_quiet = 0; // frames since it began; frames with nothing alive
};

const char* ext_of(const char* p) {
    const char* dot = strrchr(p, '.');
    const char* slash = strrchr(p, '/');
    return dot && (!slash || dot > slash) ? dot : "";
}

// The folder and the file's name without its extension.
void split(const char* p, LocalPath& dir, LocalPath& stem) {
    const char* slash = strrchr(p, '/');
    if (slash) dir.set(p, (usize)(slash - p));
    else dir.set(".");
    const char* name = slash ? slash + 1 : p;
    const char* dot = strrchr(name, '.');
    stem.set(name, dot ? (usize)(dot - name) : strlen(name));
}

// ---- the watch ----------------------------------------------------------------------------

// goldberg beside this program, or on PATH.
void goldberg_path(LocalPath& out) {
    LocalPath dir;
    if (platform_exe_dir(dir)) {
        out.setf("%sgoldberg", dir.c_str());
        if (io_is_file(out.c_str())) return;
        out.setf("%sgoldberg.exe", dir.c_str());
        if (io_is_file(out.c_str())) return;
    }
    out.set("goldberg");
}

// A watch of the source's folder into this viewer's work tree, for this source alone.
bool start_watch(Viewer& v, const char* source) {
    LocalPath dir, stem, exe_dir, work, out, state, root, goldberg;
    split(source, dir, stem);
    if (!platform_exe_dir(exe_dir)) return false;
    work.setf("%s../viewer3/%016llx", exe_dir.c_str(), (unsigned long long)hash_str(source));
    out.setf("%s/out", work.c_str());
    state.setf("%s/state.json", work.c_str());
    root.setf("view=%s", dir.c_str());
    const char* cooked = v.effect_mode ? "eok" : "mok";
    io_make_dirs(out.c_str());
    goldberg_path(goldberg);
    const char* argv[] = {goldberg.c_str(), "watch", "--root", root.c_str(), "--out", out.c_str(), "--state", state.c_str()};
    ProcessDesc d;
    d.argv = Span<const char* const>(argv, KV_COUNTOF(argv));
    if (!v.watch.spawn(d)) { KV_ERROR("viewer3", "goldberg would not start (%s): build it (cd tools/goldberg && kormake dev)", v.watch.error); return false; }
    v.watching = true;
    v.disk_root.setf("%s/view", out.c_str());
    io_make_dirs(v.disk_root.c_str());
    v.asset_root.set("view/");
    v.asset.setf("view/%s.%s", stem.c_str(), cooked);
    format(v.cook_line, sizeof v.cook_line, "cooking %s", source);
    KV_INFO("viewer3", "watching %s with goldberg; the cook is %s", dir.c_str(), out.c_str());
    return true;
}

// The watch's output, a line at a time: its summary lines and failures become the status.
void drain_watch(Viewer& v) {
    if (!v.watching) return;
    char buf[2048];
    for (u32 pass = 0; pass < 2; ++pass)
        for (i32 n; (n = pass ? v.watch.read_err(buf, sizeof buf) : v.watch.read_out(buf, sizeof buf)) > 0;)
            memcpy(v.out_tail.push_n(n), buf, (usize)n);
    u32 start = 0;
    for (u32 i = 0; i < v.out_tail.len; ++i) {
        if (v.out_tail[i] != '\n') continue;
        v.out_tail[i] = 0;
        const char* line = v.out_tail.data + start;
        if (*line) {
            KV_INFO("viewer3", "goldberg: %s", line);
            // The watch cooks the whole folder: a line about another of its files is not this one's.
            bool about = !strncmp(line, "goldberg: view:", 15);
            bool ours = about && !strncmp(line + 15, v.src_file.c_str(), v.src_file.len()) && line[15 + v.src_file.len()] == ':';
            if (ours || (!about && (strstr(line, "fail") || strstr(line, "error")))) format(v.cook_line, sizeof v.cook_line, "%s", line);
        }
        start = i + 1;
    }
    if (start) { memmove(v.out_tail.data, v.out_tail.data + start, v.out_tail.len - start); v.out_tail.len -= start; }
    if (!v.watch.running()) {
        format(v.cook_line, sizeof v.cook_line, "goldberg's watch ended (exit %d)", v.watch.code);
        v.watching = false;
    }
}

void stop_watch(Viewer& v) {
    if (!v.watch.is_open()) return;
    v.watch.kill();
    v.watch.close();
    v.watching = false;
}

// ---- the model's files ----------------------------------------------------------------------

void watch_file(Viewer& v, const char* asset) {
    if (v.file_count >= kWatched) return;
    for (u32 i = 0; i < v.file_count; ++i) if (!strcmp(v.files[i].asset.c_str(), asset)) return;
    const char* rel = asset;
    usize n = strlen(v.asset_root.c_str());
    if (n && !strncmp(rel, v.asset_root.c_str(), n)) rel += n;
    Watched& w = v.files[v.file_count++];
    w.asset.set(asset);
    w.disk.setf("%s/%s", v.disk_root.c_str(), rel);
}

// The .mok's bytes: its statistics, nodes and materials to the panel, its textures to the files
// looked at.
void read_mok(Engine& e, Viewer& v, IoBytes& b) {
    // mok_read wants 16-aligned bytes.
    Array<u8> copy;
    copy.alloc = mem_general();
    if (b.size > 0xFFFFFFF0u || !copy.reserve((u32)b.size + 16)) {
        KV_WARN("viewer3", "%s: no memory for a copy of its %llu bytes", v.files[0].disk.c_str(), (unsigned long long)b.size);
        return;
    }
    u8* at = (u8*)(((usize)copy.data + 15) & ~(usize)15);
    memcpy(at, b.data, b.size);
    MokView m;
    const char* why = nullptr;
    if (!mok_read(at, b.size, &m, &why)) {
        KV_WARN("viewer3", "%s: %s", v.files[0].disk.c_str(), why);
        copy.free();
        return;
    }
    u64 tris = 0, verts = 0;
    for (const MokPrimitive& p : m.primitives) { tris += p.index_count / 3; verts += p.vertex_count; }
    // Its textures, each once: looked at with it (their sizes are the panel's texture memory).
    v.textures = 0;
    for (const MokMaterial& mat : m.materials) {
        const MokTexture* t[5] = {&mat.base_color_tex, &mat.metal_rough_tex, &mat.normal_tex, &mat.occlusion_tex, &mat.emissive_tex};
        for (const MokTexture* x : t) {
            if (x->path == kMokNone) continue;
            const char* path = m.str(x->path);
            bool seen = false;
            for (u32 i = 1; i < v.file_count && !seen; ++i) seen = !strcmp(v.files[i].asset.c_str(), path);
            if (!seen) watch_file(v, path);
            ++v.textures;
        }
    }
    char line[160];
    format(line, sizeof line, "%u nodes, %u meshes, %u primitives, %u colliders", m.nodes.len, m.meshes.len, m.primitives.len, m.colliders.len);
    krome_set(e, v.screen, "stats1", line);
    format(line, sizeof line, "%llu vertices, %llu triangles, %u materials", (unsigned long long)verts, (unsigned long long)tris, m.materials.len);
    krome_set(e, v.screen, "stats2", line);

    MemScope scope;
    JsonBuilder jb(mem_scratch());
    // The nodes, depth first from the roots.
    JsonRef nodes = jb.array();
    u32 stack[256], depth[256], top = 0;
    for (u32 i = m.roots.len; i-- > 0 && top < 256;) { stack[top] = m.roots[i]; depth[top++] = 0; }
    while (top) {
        --top;
        u32 n = stack[top], d = depth[top];
        const MokNode& node = m.nodes[n];
        JsonRef row = jb.object();
        const char* name = m.str(node.name);
        jb.set(row, "name", jb.string(*name ? name : "(unnamed)"));
        jb.set(row, "indent", jb.integer(12 * (i64)d));
        char prims[32] = "";
        if (node.mesh != kMokNone) format(prims, sizeof prims, "%u prim", m.meshes[node.mesh].primitive_count);
        jb.set(row, "prims", jb.string(prims));
        jb.push(nodes, row);
        for (u32 c = m.nodes.len; c-- > 0;)
            if (m.nodes[c].parent == n && top < 256) { stack[top] = c; depth[top++] = d + 1; }
    }
    // The materials.
    JsonRef mats = jb.array();
    static const char* const k_alpha[] = {"opaque", "mask", "blend (drawn as mask)"};
    for (const MokMaterial& mat : m.materials) {
        JsonRef row = jb.object();
        const char* name = m.str(mat.name);
        jb.set(row, "name", jb.string(*name ? name : "(unnamed)"));
        char a[160], bline[200];
        format(a, sizeof a, "%s%s%s; base %.2f %.2f %.2f %.2f; metal %.2f, rough %.2f", k_alpha[mat.alpha_mode < 3 ? mat.alpha_mode : 0],
               (mat.flags & kMokUnlit) ? ", unlit" : "", (mat.flags & kMokDoubleSided) ? ", two-sided" : "",
               mat.base_color[0], mat.base_color[1], mat.base_color[2], mat.base_color[3], mat.metallic, mat.roughness);
        bline[0] = 0;
        const MokTexture* t[5] = {&mat.base_color_tex, &mat.metal_rough_tex, &mat.normal_tex, &mat.occlusion_tex, &mat.emissive_tex};
        static const char* const k_map[5] = {"base", "metal/rough", "normal", "occlusion", "emissive"};
        u32 at_b = 0;
        for (u32 k = 0; k < 5; ++k) {
            if (t[k]->path == kMokNone) continue;
            at_b += format(bline + at_b, sizeof bline - at_b, "%s%s (uv%u)", at_b ? ", " : "maps: ", k_map[k], t[k]->uv_set);
            if (at_b >= sizeof bline) break;
        }
        if (mat.emissive[0] + mat.emissive[1] + mat.emissive[2] > 0.0f && at_b < sizeof bline)
            format(bline + at_b, sizeof bline - at_b, "%semissive %.2f %.2f %.2f x %.1f", at_b ? "; " : "", mat.emissive[0], mat.emissive[1], mat.emissive[2], mat.emissive_strength);
        jb.set(row, "a", jb.string(a));
        jb.set(row, "b", jb.string(bline));
        jb.push(mats, row);
    }
    auto send = [&](const char* key, JsonRef list) {
        JsonDoc doc;
        Array<u8> k{};
        if (jb.finish(list, doc)) kbor_write(doc, k);
        krome_set_doc(e, v.screen, key, k.data, k.len);
        k.free();
    };
    send("nodes", nodes);
    send("materials", mats);
    jb.free();
    copy.free();
}

// Four times a second each file is looked at again (a stat through the I/O queue); when the
// .mok is first there it is loaded, and when any file's time moves the cook wrote it again:
// reloaded, and model3 builds the model again. The .mok's bytes are read for the panel.
void look(Engine& e, Viewer& v) {
    IoQueue* q = platform_io(e);
    // An effect: loaded once its .eok is there; particle3 builds it again when the cook writes it.
    auto load = [&]() {
        if (v.effect_mode) v.effect = particle3_effect_load(e, v.asset.c_str());
        else v.model = model3_load(e, v.asset.c_str());
        v.loading = true;
    };
    if (!q || v.disk_root.empty()) {
        if (!v.loading && !v.asset.empty()) load();
        return;
    }
    bool mok_again = false;
    for (u32 i = 0; i < v.file_count; ++i) {
        Watched& w = v.files[i];
        IoCompletion c;
        if (w.stat.is_null() || !q->take(w.stat, &c)) continue;
        w.stat = Handle{};
        if (c.status != IoStatus::Done || !c.stat.is_file()) continue;
        w.size = c.stat.size;
        if (c.stat.mtime_ns == w.mtime) continue;
        bool first = w.mtime == 0;
        w.mtime = c.stat.mtime_ns;
        if (i == 0) {
            mok_again = !v.effect_mode;
            if (!v.loading) { load(); continue; }
        }
        if (!first || i == 0) asset_reload(e, w.asset.c_str());
    }
    if (mok_again && v.mok_read.is_null()) {
        IoRequest r;
        r.path = v.files[0].disk.c_str();
        v.mok_read = q->read_file(r);
    }
    IoCompletion c;
    if (!v.mok_read.is_null() && q->take(v.mok_read, &c)) {
        v.mok_read = Handle{};
        if (c.status == IoStatus::Done) read_mok(e, v, c.bytes);
        c.bytes.free();
    }
    // The texture memory, from the sizes.
    u64 bytes = 0;
    for (u32 i = 1; i < v.file_count; ++i) bytes += v.files[i].size;
    char tex[64];
    format(tex, sizeof tex, "%u textures, %.1f MB", v.textures, (f64)bytes / (1024.0 * 1024.0));
    if (strcmp(tex, v.sent_tex)) { memcpy(v.sent_tex, tex, sizeof tex); krome_set(e, v.screen, "stats3", tex); }
    f64 now = time_now();
    if (now < v.next_look) return;
    v.next_look = now + 0.25;
    for (u32 i = 0; i < v.file_count; ++i) {
        Watched& w = v.files[i];
        if (!w.stat.is_null()) continue;
        IoRequest r;
        r.path = w.disk.c_str();
        w.stat = q->stat_file(r);
    }
}

// ---- the panel's settings -------------------------------------------------------------------

f32 num(Engine& e, Name s, const char* key, f32 fallback) {
    const char* t = krome_model_text(e, s, key);
    if (!t || !*t) return fallback;
    return (f32)strtod(t, nullptr);
}
bool flag(Engine& e, Name s, const char* key) {
    const char* t = krome_model_text(e, s, key);
    return t && (!strcmp(t, "true") || !strcmp(t, "1"));
}

Debug3View debug_of(const char* t) {
    static const char* const k_ids[] = {"shaded", "base", "normals", "roughness", "metallic", "occlusion", "emissive", "lights", "mips"};
    for (u32 i = 0; i < KV_COUNTOF(k_ids); ++i) if (t && !strcmp(t, k_ids[i])) return (Debug3View)i;
    return Debug3View::None;
}

// The view's light, fog, sky and the rest, as the panel has them.
void settings(Engine& e, Viewer& v, Camera3& cam) {
    Name s = v.screen;
    cam.debug = debug_of(krome_model_text(e, s, "debug"));
    const char* tm = krome_model_text(e, s, "tonemap");
    cam.tonemap = tm && !strcmp(tm, "filmic") ? Tonemap3::Filmic : tm && !strcmp(tm, "none") ? Tonemap3::None : Tonemap3::Neutral;
    cam.exposure = num(e, s, "exposure", 1.0f);
    cam.samples = flag(e, s, "msaa") ? 4 : 1;
    Environment3& env = cam.env;
    f32 amb = num(e, s, "ambient", 0.5f);
    env.hemisphere = true;
    env.ambient = color_rgba(0.42f * amb, 0.45f * amb, 0.5f * amb);
    env.ambient_ground = color_rgba(0.16f * amb, 0.15f * amb, 0.14f * amb);
    env.sun_count = flag(e, s, "sun") ? 1 : 0;
    f32 turn = num(e, s, "sun_turn", 40.0f) * (KV_PI / 180.0f);
    env.suns[0].direction = normalize(vec3{-sin(turn), -0.8f, -cos(turn)});
    env.suns[0].color = color_rgba(1.0f, 0.97f, 0.92f);
    env.suns[0].lux = num(e, s, "sun_lux", 3.0f);
    env.fog = flag(e, s, "fog") ? Fog3::Exp2 : Fog3::None;
    env.fog_density = num(e, s, "fog_density", 0.02f) / (v.radius > 0.0f ? v.radius : 1.0f);
    env.fog_color = color_rgba(0.55f, 0.58f, 0.62f);
    env.sky = flag(e, s, "sky") ? Sky3::Gradient : Sky3::None;
    env.sky_fog = env.fog != Fog3::None;
    cam.clear = true;
    cam.clear_color = v.effect_mode ? color_rgba(0.004f, 0.004f, 0.005f) : color_rgba(0.08f, 0.08f, 0.09f); // an effect on near black, as Effekseer's editor shows one
}

// ---- the tick -------------------------------------------------------------------------------

void frame_model(Viewer& v, const Model3& m) {
    vec3 half = (m.box.max - m.box.min) * 0.5f;
    v.target = m.box.min + half;
    v.radius = length(half);
    if (!(v.radius > 1e-6f)) v.radius = 1.0f;
    v.distance = v.radius / sin(0.5f * 0.7f) * 1.15f;
}

// ---- --tileset (3D slice 3) -------------------------------------------------------------------
constexpr u32 kTilePixels = 64, kTileColumns = 16;

// Whether node `n` is `root` or under it.
bool under(const Model3& m, u32 n, u32 root) {
    for (u32 steps = 0; n < m.nodes.len && steps <= m.nodes.len; n = m.nodes[n].parent, ++steps)
        if (n == root) return true;
    return false;
}

// A kit's Tiled tileset: its pieces (the top-level nodes with something to draw) each in a
// cell of a grid under a camera looking straight down, map x to the right and map y down
// the picture as Tiled has them; a screenshot, cut to the rows used, as <stem>.png; and
// <stem>.tsj with a tile a piece, its `model` (the kit's file) and `node`. Then out.
void tileset_tick(TickContext& ctx, Viewer& v) {
    Engine& e = *ctx.engine;
    drain_watch(v);
    if (!v.asset.empty()) look(e, v);
    const Model3Asset* a = v.loading ? model3_asset(e, v.model) : nullptr;
    if (a && a->state == Model3State::Failed) { KV_ERROR("viewer3", "--tileset: the kit did not load"); engine_request_quit(e); return; }
    if (!a || a->state != Model3State::Ready) return;
    const Model3& m = a->model;
    LocalPath ppm, png, tsj;
    ppm.setf("%s.%s.tileset.ppm", v.src_dir.c_str(), v.src_stem.c_str());
    png.setf("%s%s.png", v.src_dir.c_str(), v.src_stem.c_str());
    tsj.setf("%s%s.tsj", v.src_dir.c_str(), v.src_stem.c_str());
    if (v.ts_stage == 0) {
        KTable& rows = *ctx.write_ktable("viewer3.model");
        MemScope scope;
        Array<Placement3> world = array_in<Placement3>(mem_scratch());
        model3_node_placements(m, Placement3{}, world);
        v.ts_names.alloc = mem_general();
        for (u32 root : m.roots) {
            bool drawn = false;
            for (u32 n = 0; n < m.nodes.len && !drawn; ++n) drawn = m.nodes[n].primitive_count && under(m, n, root);
            if (!drawn) continue; // a collider of the kit's own, an empty: no piece
            if (v.ts_count == kTileColumns * kTileColumns) { KV_ERROR("viewer3", "--tileset: more than %u pieces", kTileColumns * kTileColumns); break; }
            u32 col = v.ts_count % kTileColumns, row = v.ts_count / kTileColumns;
            // Where the piece sits in the kit's own scene is not where it goes: its cell's center.
            vec3 move = point3{((f32)col + 0.5f) * v.cell, 0.0f, ((f32)row + 0.5f) * v.cell} - world[root].position;
            for (u32 n = 0; n < m.nodes.len; ++n) {
                if (!under(m, n, root)) continue;
                Placement3 at = world[n];
                at.position += move;
                for (u32 k = 0; k < m.nodes[n].primitive_count; ++k) {
                    const Model3Primitive& pr = m.primitives[m.nodes[n].first_primitive + k];
                    rows.spawn(Transform3{at}, local3_at(point3{}), Parent{}, mesh3_of(pr.mesh, pr.material));
                }
            }
            v.ts_names.push(m.nodes[root].name);
            ++v.ts_count;
        }
        if (!v.ts_count) { KV_ERROR("viewer3", "--tileset: the kit has no pieces (a piece is a top-level node with something to draw)"); engine_request_quit(e); return; }
        if (Camera3* cam = ctx.resource<Camera3>("camera3.camera")) {
            f32 span = (f32)kTileColumns * v.cell;
            cam->follow = Handle{};
            cam->projection = Projection3::Orthographic;
            cam->height = span;
            cam->near_z = 0.1f;
            cam->far_z = 200.0f;
            // Straight down, the picture's top toward -z: map y runs down it as world +z.
            cam->placement = placement3_at(point3{span * 0.5f, 100.0f, span * 0.5f}, quat_look_rotation(vec3{0, -1, 0}, vec3{0, 0, -1}));
            cam->tonemap = Tonemap3::Neutral;
            cam->exposure = 1.0f;
            cam->samples = 4;
            cam->debug = Debug3View::None;
            cam->clear = true;
            cam->clear_color = color_rgba(0.05f, 0.05f, 0.06f);
            Environment3& env = cam->env;
            env = Environment3{};
            env.hemisphere = true;
            env.ambient = color_rgba(0.5f, 0.52f, 0.55f);
            env.ambient_ground = color_rgba(0.2f, 0.2f, 0.2f);
            env.sun_count = 1;
            env.suns[0].direction = normalize(vec3{-0.35f, -1.0f, 0.25f}); // from above, a little off: walls show a side
            env.suns[0].color = color_rgba(1.0f, 0.97f, 0.92f);
            env.suns[0].lux = 2.5f;
        }
        v.ts_stage = 1;
        return;
    }
    if (v.ts_stage == 1) {
        if (++v.ts_wait < 30) return;
        if (Renderer* r = renderer_get(e)) renderer_screenshot(r, ppm.c_str());
        v.ts_stage = 2;
        v.ts_wait = 0;
        return;
    }
    if (v.ts_stage == 2 && ++v.ts_wait >= 10) {
        v.ts_stage = 3; // the files are written on the way out, outside the tick: tileset_write
        engine_request_quit(e);
    }
}

// The picture cut to the rows used and written as <stem>.png, and <stem>.tsj: at shutdown,
// where a file may be read and written in place.
void tileset_write(Viewer& v) {
    LocalPath ppm, png, tsj;
    ppm.setf("%s.%s.tileset.ppm", v.src_dir.c_str(), v.src_stem.c_str());
    png.setf("%s%s.png", v.src_dir.c_str(), v.src_stem.c_str());
    tsj.setf("%s%s.tsj", v.src_dir.c_str(), v.src_stem.c_str());
    IoBytes shot;
    PpmImage img;
    const char* why = "";
    bool ok = io_read_file(ppm.c_str(), &shot, mem_general()) && ppm_decode(shot.data, shot.size, mem_general(), img, &why);
    if (!ok) KV_ERROR("viewer3", "--tileset: the picture did not come back (%s)", why);
    if (ok && img.width != kTileColumns * kTilePixels) {
        KV_ERROR("viewer3", "--tileset: the picture is %u pixels wide, not %u: the window is not the size asked for (a scaled desktop?)", img.width, kTileColumns * kTilePixels);
        ok = false;
    }
    u32 rows_used = (v.ts_count + kTileColumns - 1) / kTileColumns;
    if (ok) {
        Array<u8> out;
        out.alloc = mem_general();
        ok = png_encode(img.rgb, img.width, rows_used * kTilePixels, 3, out, &why) && io_write_file(png.c_str(), out.data, out.len);
        out.free();
        if (!ok) KV_ERROR("viewer3", "--tileset: cannot write %s (%s)", png.c_str(), why);
    }
    if (ok) {
        // The tileset, a line a tile, the same text from the same kit anywhere.
        Array<char> t;
        t.alloc = mem_general();
        auto add = [&](const char* fmt, ...) KV_PRINTF(2, 3) {
            char line[700];
            va_list ap;
            va_start(ap, fmt);
            i32 n = vformat(line, sizeof line, fmt, ap);
            va_end(ap);
            if (n > 0) memcpy(t.push_n(n), line, (usize)n);
        };
        add("{ \"type\": \"tileset\", \"name\": \"%s\", \"tiledversion\": \"1.10\", \"version\": \"1.10\",\n", v.src_stem.c_str());
        add("  \"tilewidth\": %u, \"tileheight\": %u, \"tilecount\": %u, \"columns\": %u, \"margin\": 0, \"spacing\": 0,\n", kTilePixels, kTilePixels, v.ts_count, kTileColumns);
        add("  \"image\": \"%s.png\", \"imagewidth\": %u, \"imageheight\": %u,\n", v.src_stem.c_str(), kTileColumns * kTilePixels, rows_used * kTilePixels);
        add("  \"tiles\": [\n");
        for (u32 i = 0; i < v.ts_count; ++i)
            add("    { \"id\": %u, \"properties\": [ { \"name\": \"model\", \"type\": \"string\", \"value\": \"%s\" }, { \"name\": \"node\", \"type\": \"string\", \"value\": \"%s\" } ] }%s\n",
                i, v.src_file.c_str(), name_str(v.ts_names[i]), i + 1 < v.ts_count ? "," : "");
        add("  ]\n}\n");
        ok = io_write_file(tsj.c_str(), t.data, t.len);
        t.free();
        if (!ok) KV_ERROR("viewer3", "--tileset: cannot write %s", tsj.c_str());
    }
    if (img.rgb) free_in(mem_general(), img.rgb, (usize)img.width * img.height * 3);
    shot.free();
    io_remove(ppm.c_str());
    if (ok) KV_INFO("viewer3", "tileset: %u pieces, %s and %s (a tile %u px, a cell %g m)", v.ts_count, tsj.c_str(), png.c_str(), kTilePixels, (f64)v.cell);
}

// The model's colliders over it (3D slice 3): each by its shape under its node, a mesh
// collider by its triangles' edges. Hulls yellow, boxes orange, spheres and capsules green,
// meshes blue; over the model, since a collider that follows a surface would fight it for
// the depth.
void draw_colliders(TickContext& ctx, const Model3& m) {
    if (!m.colliders.len) return;
    MemScope scope;
    Array<Placement3> world = array_in<Placement3>(mem_scratch());
    model3_node_placements(m, Placement3{}, world);
    const u32 kMeshLines = 30000; // a level's worth of triangles would be nothing but lines
    u32 lines = 0;
    for (const Model3Collider& c : m.colliders) {
        Placement3 at = c.node < world.len ? world[c.node] : Placement3{};
        convex3 shape;
        if (model3_collider_convex(c, at, &shape)) {
            color tint = c.shape == Model3ColliderShape::Hull ? color_rgba(1.0f, 0.9f, 0.2f) : c.shape == Model3ColliderShape::Box ? color_rgba(1.0f, 0.55f, 0.15f) : color_rgba(0.3f, 1.0f, 0.5f);
            debug3_convex(ctx, shape, debug3_style(tint, 1.5f, Depth3::OnTop));
            continue;
        }
        Debug3Style st = debug3_style(color_rgba(0.35f, 0.7f, 1.0f, 0.9f), 1.0f, Depth3::OnTop);
        for (u32 i = 0; i + 2 < c.indices.len && lines < kMeshLines; i += 3) {
            point3 p[3];
            for (u32 k = 0; k < 3; ++k) p[k] = at.position + rotate(at.rotation, as_vec(c.points[c.indices[i + k]]));
            for (u32 k = 0; k < 3; ++k) debug3_line(ctx, p[k], p[(k + 1) % 3], st);
            lines += 3;
        }
    }
}

// The ground's grid and the axes, as Effekseer's editor shows them, for checking an effect or a
// model against its reference shots: a line a meter on y = 0 out to ten meters each way, and
// x red, y green, z blue a meter long from the origin, over the grid.
void draw_grid(TickContext& ctx) {
    const i32 kReach = 10;
    Debug3Style st = debug3_style(color_rgba(0.55f, 0.55f, 0.58f), 1.5f, Depth3::Tested);
    for (i32 k = -kReach; k <= kReach; ++k) {
        f32 a = (f32)k, r = (f32)kReach;
        debug3_line(ctx, point3{a, 0.0f, -r}, point3{a, 0.0f, r}, st);
        debug3_line(ctx, point3{-r, 0.0f, a}, point3{r, 0.0f, a}, st);
    }
    debug3_line(ctx, point3{0, 0, 0}, point3{1, 0, 0}, debug3_style(color_rgba(1.0f, 0.15f, 0.15f), 2.0f, Depth3::OnTop));
    debug3_line(ctx, point3{0, 0, 0}, point3{0, 1, 0}, debug3_style(color_rgba(0.15f, 1.0f, 0.15f), 2.0f, Depth3::OnTop));
    debug3_line(ctx, point3{0, 0, 0}, point3{0, 0, 1}, debug3_style(color_rgba(0.2f, 0.35f, 1.0f), 2.0f, Depth3::OnTop));
}

// ---- clips (3D slice 4) ------------------------------------------------------------------------

constexpr f32 kStep = 1.0f / 30.0f;   // a step, paused: a frame of Mixamo's 30
constexpr f32 kFade = 0.3f;           // the crossfade's length

// The model's clips from the keys: N the next at once, C the next crossfaded, B the bind pose,
// Space pauses, and paused, the left and right arrows step back and on a frame.
void clip_keys(Engine& e, Viewer& v, const InputState& s, const Model3& m, Animator3& a) {
    const Key keys[6] = {Key::N, Key::C, Key::B, Key::Space, Key::Left, Key::Right};
    bool hit[6];
    for (u32 i = 0; i < 6; ++i) { bool d = s.down(keys[i]); hit[i] = d && !v.key_was[i]; v.key_was[i] = d; }
    u32 n = m.clips.len;
    if (n && (hit[0] || hit[1])) {
        v.clip = v.clip == kAnim3None ? 0 : (v.clip + 1) % n;
        anim3_play(a, v.clip, hit[1] ? kFade : 0.0f);
    }
    if (hit[2]) { v.clip = kAnim3None; anim3_play(a, kAnim3None, 0.0f); }
    if (hit[3]) v.paused = !v.paused;
    a.rate = v.paused ? 0.0f : 1.0f;
    a.from_rate = a.rate;
    if (v.paused && (hit[4] || hit[5]) && a.clip < n) {
        f32 d = m.clips[a.clip].duration;
        f32 t = a.time + (hit[5] ? kStep : -kStep);
        if (d > 0.0f) { while (t < 0.0f) t += d; while (t > d) t -= d; }
        a.time = t;
    }
    char line[160];
    if (!n) format(line, sizeof line, "no clips");
    else if (a.clip >= n) format(line, sizeof line, "bind pose; %u clip%s (N, C: the next)", n, n == 1 ? "" : "s");
    else format(line, sizeof line, "%s %u/%u: %.2f of %.2f s%s%s", name_str(m.clips[a.clip].name), a.clip + 1, n, (f64)a.time,
                (f64)m.clips[a.clip].duration, a.from != kAnim3None && a.fade_at < a.fade ? ", fading" : "", v.paused ? ", paused" : "");
    if (strcmp(line, v.sent_clip)) { memcpy(v.sent_clip, line, sizeof line); krome_set(e, v.screen, "clip", line); }
}

// The skeleton over the model (3D slice 4): a line from each joint to its parent joint, a
// small cross at each, posed as the animator has it at the tick.
void draw_skeleton(TickContext& ctx, const Model3& m, const Animator3& a, f32 size) {
    if (!m.skin_joints.len) return;
    MemScope scope;
    Placement3* locals = arena_push_n<Placement3>(*scope.arena, m.nodes.len);
    Placement3* scratch = arena_push_n<Placement3>(*scope.arena, m.nodes.len);
    bool* joint = arena_push_n<bool>(*scope.arena, m.nodes.len);
    if (!locals || !scratch || !joint) { // no memory to pose it: no skeleton this tick, said once
        static bool said = false;
        if (!said) KV_WARN("viewer3", "no memory to pose the skeleton: not drawn while it lasts");
        said = true;
        return;
    }
    for (u32 i = 0; i < m.nodes.len; ++i) joint[i] = false;
    for (u32 j : m.skin_joints) if (j < m.nodes.len) joint[j] = true;
    anim3_locals(m, a, locals, scratch);
    Debug3Style bone = debug3_style(color_rgba(0.3f, 0.9f, 1.0f), 1.5f, Depth3::OnTop);
    Debug3Style mark = debug3_style(color_rgba(1.0f, 0.95f, 0.4f), 1.5f, Depth3::OnTop);
    f32 r = size * 0.006f;
    for (u32 i = 0; i < m.nodes.len; ++i) {
        if (!joint[i]) continue;
        point3 at = anim3_model_space(m, locals, i).position;
        debug3_line(ctx, at - vec3{r, 0, 0}, at + vec3{r, 0, 0}, mark);
        debug3_line(ctx, at - vec3{0, r, 0}, at + vec3{0, r, 0}, mark);
        debug3_line(ctx, at - vec3{0, 0, r}, at + vec3{0, 0, r}, mark);
        u32 p = m.nodes[i].parent;
        if (p < m.nodes.len && joint[p]) debug3_line(ctx, anim3_model_space(m, locals, p).position, at, bone);
    }
}

// The effect (3D slice 5): its row at the origin once it is built, again when R starts it over
// and when it has played out (as Effekseer's editor replays one); Space stops and starts its
// emission; the status line counts it.
void effect_tick(TickContext& ctx, Viewer& v) {
    Engine& e = *ctx.engine;
    KTable& rows = *ctx.write_ktable("viewer3.effect");
    if (!v.effect_look && !v.screen.is_null() && krome_settled(e)) {
        krome_set_bool(e, v.screen, "sky", false);
        krome_set(e, v.screen, "tonemap", "none");
        v.effect_look = true;
    }
    const ParticleEffect3* fx = v.loading ? particle3_effect(e, v.effect) : nullptr;
    const Input* in = ctx.resource<const Input>("input.state");
    bool r = in && in->sampled.down(Key::R), space = in && in->sampled.down(Key::Space);
    // Played out: nothing alive a while after it began, and still playing.
    if (particle3_alive(e)) v.fx_quiet = 0;
    else if (v.fx_frames > 10) ++v.fx_quiet;
    bool again = (r && !v.r_was) || (v.fx_playing && v.fx_quiet > 30);
    if (space && !v.space_was) v.fx_playing = !v.fx_playing;
    v.r_was = r;
    v.space_was = space;
    if (fx && (v.effect_row.is_null() || again)) {
        if (!v.effect_row.is_null()) ctx.destroy(v.effect_row);
        Effect3 ef;
        ef.effect = v.effect;
        ef.seed = 1;
        v.effect_row = rows.spawn(transform3_at(point3{}), ef);
        v.fx_frames = 0;
        v.fx_quiet = 0;
    }
    if (Effect3* ef = v.effect_row.is_null() ? nullptr : rows.get<Effect3>(v.effect_row)) ef->playing = v.fx_playing;
    if (fx) ++v.fx_frames;
    char status[256];
    if (!v.loading) format(status, sizeof status, "%s", v.cook_line[0] ? v.cook_line : "no effect");
    else if (particle3_effect_failed(e, v.effect)) format(status, sizeof status, "%s did not load (see the log)", v.asset.c_str());
    else if (!fx) format(status, sizeof status, "loading %s. %s", v.asset.c_str(), v.cook_line);
    else format(status, sizeof status, "%u emitters, %u particles%s; R again, Space %s. %s", fx->emitters.len, particle3_alive(e),
                v.fx_playing ? "" : " (stopped)", v.fx_playing ? "stops" : "starts", v.cook_line);
    if (strcmp(status, v.sent_status)) {
        memcpy(v.sent_status, status, sizeof status);
        krome_set(e, v.screen, "status", status);
        krome_set(e, v.screen, "title", v.title.empty() ? "viewer3" : v.title.c_str());
    }
}

void viewer_tick(TickContext& ctx) {
    Viewer& v = ctx.state_as<Viewer>();
    Engine& e = *ctx.engine;
    if (v.tileset) { tileset_tick(ctx, v); return; }
    drain_watch(v);
    // The panel first: what is sent before its screen is built, its own model would replace.
    if (!krome_ready(e, v.screen)) return;
    if (!v.asset.empty()) look(e, v);
    if (v.effect_mode) effect_tick(ctx, v);

    // The model: spawned once built, and again each time it is built anew.
    KTable& rows = *ctx.write_ktable("viewer3.model");
    const Model3Asset* a = v.loading && !v.effect_mode ? model3_asset(e, v.model) : nullptr;
    char status[256];
    if (v.effect_mode) status[0] = 0;
    else if (!a) format(status, sizeof status, "%s", v.cook_line[0] ? v.cook_line : "no model: give a .blend, .gltf, .glb or .mok");
    else if (a->state == Model3State::Pending) format(status, sizeof status, "loading %s", v.asset.c_str());
    else if (a->state == Model3State::Failed) format(status, sizeof status, "%s did not load (see the log)", v.asset.c_str());
    else format(status, sizeof status, "built %u time%s. %s", a->generation + 1, a->generation ? "s" : "", v.cook_line);
    if (!v.effect_mode && strcmp(status, v.sent_status)) {
        memcpy(v.sent_status, status, sizeof status);
        krome_set(e, v.screen, "status", status);
        krome_set(e, v.screen, "title", v.title.empty() ? "viewer3" : v.title.c_str());
    }
    if (a && a->state == Model3State::Ready && a->generation != v.spawned) {
        if (!v.root.is_null()) ctx.destroy(v.root);
        v.root = model3_spawn(rows, a->model, Placement3{});
        v.spawned = a->generation;
        // Its clips: the first playing, or the one that played before it was built again.
        if (Animator3* an = v.root.is_null() ? nullptr : rows.get<Animator3>(v.root)) {
            *an = animator3_of(v.model);
            if (v.clip_name) {
                u32 c = model3_clip_find(a->model, name_intern(v.clip_name));
                if (c == kAnim3None) KV_WARN("viewer3", "--clip: the model has no clip '%s'", v.clip_name);
                else v.clip = c;
                v.clip_name = nullptr;
            }
            if (v.clip >= a->model.clips.len) v.clip = a->model.clips.len ? 0 : kAnim3None;
            anim3_play(*an, v.clip, 0.0f);
            if (v.clip_time >= 0.0f && v.clip != kAnim3None) {
                an->time = clampf(v.clip_time, 0.0f, a->model.clips[v.clip].duration);
                an->rate = 0.0f;
                v.paused = true;
                v.clip_time = -1.0f;
            }
        }
        KV_INFO("viewer3", "%s %s (%u nodes, %u primitives)", a->generation ? "built again:" : "shown:", v.asset.c_str(), a->model.nodes.len, a->model.primitives.len);
        if (!v.framed) { frame_model(v, a->model); v.framed = true; }
    }

    if (flag(e, v.screen, "grid")) draw_grid(ctx);
    if (a && a->state == Model3State::Ready && flag(e, v.screen, "colliders")) draw_colliders(ctx, a->model);
    Animator3* an = a && a->state == Model3State::Ready && !v.root.is_null() ? rows.get<Animator3>(v.root) : nullptr;
    if (an && flag(e, v.screen, "skeleton")) draw_skeleton(ctx, a->model, *an, v.radius);
    if (an && v.shot) clip_keys(e, v, InputState{}, a->model, *an); // the panel's clip line, for a shot

    // The camera: drag to turn, the wheel to come nearer, F to frame again; not over the panel.
    const Input* in = ctx.resource<const Input>("input.state");
    Camera3* cam = ctx.resource<Camera3>("camera3.camera");
    if (in && cam && !camera3_free(e)) {
        const InputState& s = in->sampled;
        HostWindow* w = platform_window_by_id(e, 0);
        f32 scale = w ? w->pixel_scale() : 1.0f;
        rect2 panel;
        bool over = krome_find_rect(e, v.screen, "panel", &panel) && s.mouse.x / scale >= panel.x;
        if (s.mouse.down(MouseButton::Left)) {
            if (!v.dragging && !over) v.dragging = true, v.mx = s.mouse.x, v.my = s.mouse.y;
            if (v.dragging) {
                v.yaw -= (s.mouse.x - v.mx) * 0.008f;
                v.pitch = clampf(v.pitch + (s.mouse.y - v.my) * 0.008f, -1.5f, 1.5f);
                v.mx = s.mouse.x;
                v.my = s.mouse.y;
            }
        } else {
            v.dragging = false;
        }
        if (!over && s.mouse.wheel != 0.0f) v.distance *= pow(0.88f, s.mouse.wheel);
        if (an && !over) clip_keys(e, v, s, a->model, *an);
        bool f = s.down(Key::F);
        if (f && !v.f_was && a && a->state == Model3State::Ready) frame_model(v, a->model);
        v.f_was = f;
        bool f12 = s.down(Key::F12);
        if (f12 && !v.f12_was) {
            char path[64];
            format(path, sizeof path, "viewer3-%u.ppm", ++v.shots);
            if (Renderer* r = renderer_get(e)) renderer_screenshot(r, path);
            KV_INFO("viewer3", "screenshot: %s", path);
        }
        v.f12_was = f12;
        cam->follow = Handle{};
        cam->placement = camera3_orbit(v.target, v.yaw, v.pitch, v.distance);
        cam->fov_y = 0.7f;
        cam->near_z = v.radius * 0.01f;
        settings(e, v, *cam);
    }

    // The point lights: on a ring about the model, above its middle, turning if asked.
    KTable& lights = *ctx.write_ktable("viewer3.lights");
    u32 want = (u32)clampf(num(e, v.screen, "points", 0.0f), 0.0f, (f32)kPoints);
    if (flag(e, v.screen, "spin")) v.spin += (f32)ctx.dt * 0.6f;
    f32 cd = num(e, v.screen, "point_cd", 8.0f) * v.radius * v.radius;
    static const color k_tints[kPoints] = {color_rgba(1.0f, 0.85f, 0.7f), color_rgba(0.7f, 0.8f, 1.0f), color_rgba(1.0f, 0.45f, 0.4f), color_rgba(0.5f, 1.0f, 0.6f)};
    for (u32 i = 0; i < kPoints; ++i) {
        if (i >= want) {
            if (!v.points[i].is_null()) { ctx.destroy(v.points[i]); v.points[i] = Handle{}; }
            continue;
        }
        f32 t = v.spin + (f32)i * (2.0f * KV_PI / (f32)kPoints);
        point3 at = v.target + vec3{cos(t) * v.radius * 1.3f, v.radius * 0.6f, sin(t) * v.radius * 1.3f};
        if (v.points[i].is_null()) v.points[i] = lights.spawn(transform3_at(at), light3_of(k_tints[i], cd, v.radius * 4.0f));
        else if (Transform3* tr = lights.get<Transform3>(v.points[i])) { tr->position = at; lights.get<Light3>(v.points[i])->candela = cd; }
    }

    // --shot: an effect --clip-time seconds after it began (half a second without it).
    if (v.shot && v.effect_mode && !v.shot_taken && v.fx_frames == (v.clip_time >= 0.0f ? (u32)(v.clip_time * 60.0f + 0.5f) : 30u)) {
        if (Renderer* r = renderer_get(e)) renderer_screenshot(r, v.shot);
        v.shot_taken = true;
        v.shot_wait = 30;
        KV_INFO("viewer3", "shot: %s", v.shot);
    }
    if (v.shot && v.effect_mode && particle3_effect_failed(e, v.effect)) { KV_ERROR("viewer3", "--shot: the effect did not load"); engine_request_quit(e); }
    // --shot: once the model is drawn and the panel settled, a picture, then out.
    if (v.shot && a && a->state == Model3State::Ready && krome_settled(e) && !v.shot_taken) {
        if (++v.shot_wait == 30) {
            if (Renderer* r = renderer_get(e)) renderer_screenshot(r, v.shot);
            v.shot_taken = true;
            KV_INFO("viewer3", "shot: %s", v.shot);
        }
    } else if (v.shot_taken && ++v.shot_wait > 40) {
        engine_request_quit(e);
    }
    if (v.shot && a && a->state == Model3State::Failed) { KV_ERROR("viewer3", "--shot: the model did not load"); engine_request_quit(e); }

    for (const ExitRequested& x : ctx.received<ExitRequested>()) {
        KV_UNUSED(x);
        engine_request_quit(e);
    }
}

bool viewer_startup(Engine& engine, ModuleInstance& self) {
    Viewer* v = arena_push<Viewer>(self.arena);
    if (!v) return false;
    self.set_state(v);
    v->out_tail.alloc = mem_general();
    v->shot = frameloop_option(engine, "--shot");
    v->tileset = frameloop_flag(engine, "--tileset");
    v->clip_name = frameloop_option(engine, "--clip");
    if (const char* t = frameloop_option(engine, "--clip-time")) v->clip_time = (f32)strtod(t, nullptr);
    if (const char* cell = frameloop_option(engine, "--cell")) v->cell = (f32)strtod(cell, nullptr);
    if (!(v->cell > 0.0f)) { KV_ERROR("viewer3", "--cell is a tile's size in meters, more than 0"); return false; }
    if (!v->tileset) v->screen = krome_open(engine, "viewer3/ui/viewer.kimb", "viewer"); // no panel over a tileset's picture
    const char* src = g_viewer3_source;
    if (v->tileset && (!src || !strcmp(ext_of(src), ".mok"))) { KV_ERROR("viewer3", "--tileset wants the kit's source: viewer3 KIT.glb --tileset"); return false; }
    const char* asset = frameloop_option(engine, "--asset");
    if (asset) {
        // A model in this program's own tree (<exe>.assets names it), read from it on disk too.
        v->asset.set(asset);
        v->title.set(asset);
        LocalPath exe_dir, list;
        IoBytes b;
        if (platform_exe_dir(exe_dir) && (list.setf("%sviewer3.assets", exe_dir.c_str()), io_read_file(list.c_str(), &b))) {
            usize n = 0;
            while (n < b.size && b.data[n] != '\n' && b.data[n] != '\r') ++n;
            v->disk_root.set((const char*)b.data, n);
            b.free();
        }
    } else if (src) {
        const char* ext = ext_of(src);
        LocalPath dir, stem;
        split(src, dir, stem);
        v->title.setf("%s%s", stem.c_str(), ext);
        v->src_dir.setf("%s/", dir.c_str());
        v->src_stem.set(stem.c_str());
        v->src_file.setf("%s%s", stem.c_str(), ext);
        v->effect_mode = !strcmp(ext, ".efkefc") || !strcmp(ext, ".eok");
        if (v->effect_mode) { v->target = point3{0, 1.0f, 0}; v->radius = 4.0f; v->distance = 16.0f; v->yaw = -0.85f; } // where Effekseer's editor stands: as far, on the -x, +z side
        if (!strcmp(ext, ".mok") || !strcmp(ext, ".eok")) {
            v->disk_root.set(dir.c_str());
            v->asset_root.set("view/");
            v->asset.setf("view/%s%s", stem.c_str(), ext);
        } else if (!strcmp(ext, ".blend") || !strcmp(ext, ".gltf") || !strcmp(ext, ".glb") || !strcmp(ext, ".efkefc")) {
            if (frameloop_flag(engine, "--no-watch")) {
                // A watch already running: its output is the work tree start_watch would make.
                LocalPath exe_dir;
                platform_exe_dir(exe_dir);
                v->disk_root.setf("%s../viewer3/%016llx/out/view", exe_dir.c_str(), (unsigned long long)hash_str(src));
                v->asset_root.set("view/");
                v->asset.setf("view/%s.%s", stem.c_str(), v->effect_mode ? "eok" : "mok");
            } else if (!start_watch(*v, src)) {
                return false;
            }
        } else {
            KV_ERROR("viewer3", "%s: give a .blend, .gltf, .glb or .mok, or an .efkefc or .eok", src);
            return false;
        }
        // The cooked files' folder at /assets/view.
        io_make_dirs(v->disk_root.c_str());
        IoQueue* q = platform_io(engine);
        if (!q || !q->mount(v->disk_root.c_str(), "/assets/view")) { KV_ERROR("viewer3", "cannot mount %s", v->disk_root.c_str()); return false; }
    }
    if (!v->asset.empty()) watch_file(*v, v->asset.c_str());
    if (Camera3* cam = camera3_camera(engine)) cam->placement = camera3_orbit(point3{}, v->yaw, v->pitch, v->distance);
    return true;
}

void viewer_shutdown(Engine& engine, ModuleInstance& self) {
    KV_UNUSED(engine);
    Viewer* v = (Viewer*)self.state;
    if (!v) return;
    stop_watch(*v);
    if (v->ts_stage == 3) tileset_write(*v);
    v->ts_names.free();
    v->src_dir.free(); v->src_file.free(); v->src_stem.free();
    v->out_tail.free();
    for (Watched& w : v->files) { w.disk.free(); w.asset.free(); }
    v->asset.free();
    v->disk_root.free();
    v->asset_root.free();
    v->title.free();
}

constinit const KTableDesc k_ktables[] = {
    {.name = ".model", .components = "Transform3, Local3, Parent, Mesh3, Skin3, Animator3", .capacity = 16384, .cosmetic = true},
    {.name = ".lights", .components = "Transform3, Light3", .capacity = kPoints, .cosmetic = true},
    {.name = ".effect", .components = "Transform3, Effect3", .capacity = 4, .cosmetic = true},
};

constinit const SystemDesc k_systems[] = {
    {.name = ".tick", .phase = Phase::Sim, .fn = viewer_tick,
     .reads = "input.state, ExitRequested",
     .writes = ".model, .lights, .effect, camera3.camera",
     .appends = "debug3.shapes",
     .before = "anim3.advance", // the keys' plays and steps, then the tick's time
     .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(viewer3_module) = {
    .name     = "viewer3",
    .ktables  = k_ktables,
    .systems  = k_systems,
    .startup  = viewer_startup,
    .shutdown = viewer_shutdown,
    .memory   = {.reserve = 256 * 1024},
};

} // namespace kv
