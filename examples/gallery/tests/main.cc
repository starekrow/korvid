// The gallery drawn by the CPU renderer with no window (docs/PRDs/CPU-Renderer-PRD.md, SR11,
// SR13 and SR18): every scene exactly as references/cpu has it, and within the cross-backend
// tolerance of Vulkan's references (kvimagetool's defaults: 8 levels, 0.5% of the
// pixels), the game shaders run as Slang's C++. Then with --cpu-shaders none: the shaders
// scene exactly as references/cpu-none has it (its materials in their blends' pipelines, no
// post pass), every other scene as before. The scenes are the gallery's own: its source is
// built in here, and its shaders' generated modules are linked (kormake's shader_cpu rule).
#define main gallery_main
#include "korvid/core/path.h"
#include "../src/main.cc"
#undef main
#include "korvid/core/test.h"
#include "korvid/renderer-cpu/module.h"
#include "korvid/renderer-cpu-raster/raster.h"
#include "korvid/image/png.h"
#include "korvid/image/ppm.h"
#include "korvid/platform/io.h"
#include <stdio.h>

namespace {

using namespace kv;

// A whole file, or empty.
Array<u8> read_all(const char* path) {
    Array<u8> out{};
    FILE* f = fopen(path, "rb");
    if (!f) return out;
    u8 buf[65536];
    for (usize n; (n = fread(buf, 1, sizeof buf, f)) > 0;) memcpy(out.push_n((u32)n), buf, n);
    fclose(f);
    return out;
}

// The gallery's references, of the source tree (module.lua's test_files).
void reference_path(char* out, usize cap, const char* backend, const char* scene) {
    char rel[300];
    snprintf(rel, sizeof rel, "examples/gallery/references/%s/gallery_%s.png", backend, scene);
    test_source_path(out, cap, rel);
}

// The scene's picture against a reference: the pixels past `threshold` levels (any
// channel), and the largest difference.
bool compare(const char* dir, const char* backend, const char* scene, u32 threshold, f64 max_fraction) {
    char path[1024];
    snprintf(path, sizeof path, "%s/gallery_%s.ppm", dir, scene);
    Array<u8> a = read_all(path);
    reference_path(path, sizeof path, backend, scene);
    Array<u8> b = read_all(path);
    PpmImage pa;
    PngImage pb;
    const char* why = "";
    bool ok = a.len && b.len && ppm_decode(a.data, a.len, mem_general(), pa, &why) && png_decode(b.data, b.len, mem_general(), pb, &why);
    u32 off = 0, worst = 0;
    if (ok && (pa.width != pb.width || pa.height != pb.height)) { why = "sizes differ"; ok = false; }
    if (ok)
        for (u32 i = 0; i < pa.width * pa.height; ++i)
            for (u32 c = 0; c < 3; ++c) {
                i32 d = (i32)pa.rgb[i * 3 + c] - (i32)pb.rgba[i * 4 + c];
                u32 ad = (u32)(d < 0 ? -d : d);
                if (ad > worst) worst = ad;
                if (ad > threshold) { ++off; break; }
            }
    f64 fraction = ok ? (f64)off / ((f64)pa.width * pa.height) : 1.0;
    if (ok && fraction > max_fraction) ok = false;
    if (!ok) KV_ERROR("test", "%s against %s: %s%u pixels past %u (largest %u)", scene, backend, *why ? why : "", off, threshold, worst);
    if (pa.rgb) free_in(mem_general(), pa.rgb, (usize)pa.width * pa.height * 3);
    if (pb.rgba) free_in(mem_general(), pb.rgba, (usize)pb.width * pb.height * 4);
    a.free();
    b.free();
    return ok;
}

} // namespace

// A test program has no generated module list: the gallery's run needs the platform, the
// CPU renderer, headless, and its two shaders' CPU forms.
namespace kv {
extern const ModuleDesc gallery_gallery_rings_cpu_module;
extern const ModuleDesc gallery_gallery_post_cpu_module;
} // namespace kv
kv::Span<const kv::ModuleDesc* const> kv_module_list() {
    static const kv::ModuleDesc* const list[] = {&kv::platform_module, &kv::renderer_cpu_module, &kv::gallery_gallery_rings_cpu_module,
                                                 &kv::gallery_gallery_post_cpu_module};
    return kv::Span<const kv::ModuleDesc* const>(list, KV_COUNTOF(list));
}

int main() {
    TestCtx c;
    c.begin("gallery on the CPU, headless");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("kv-gallery-cpu", dir));
    char a0[] = "gallery", a1[] = "--headless", a2[] = "--out", a3[] = "--cpu-shaders", a4[] = "none";
    char* argv[] = {a0, a1, a2, dir.data(), nullptr};
    KV_CHECK(c, run(4, argv) == 0);
    // Every scene the CPU draws, exactly as before, and within the tolerance of the GPU's.
    const char* const all[] = {"blends", "transform", "filter", "sort", "interpolate_0", "interpolate_50", "interpolate_90", "camera", "shaders", "ui"};
    // The 3D scenes (3D slices 1 to 3): exact against the CPU's own; against Vulkan's by the
    // perceptual measure, in the render gate (tools/render-gate.sh).
    const char* const three[] = {"cubes3", "ortho3", "depth3", "tonemap3_none", "tonemap3_neutral", "tonemap3_filmic", "debug3",
                                 "mips3", "pbr3", "lights3", "normal3", "fog3_linear", "fog3_exp", "fog3_exp2", "sky3_gradient",
                                 "sky3_cube", "msaa3_1x", "msaa3_4x", "models3_transform", "models3_settings", "models3_coords", "models3_orientation",
                                 "models3_alpha", "models3_spheres", "models3_unlit", "models3_normals", "models3_mirror",
                                 "models3_emissive", "level3", "collide3"};
    // A ship build has no debug drawing, and the gallery leaves those two scenes out.
    auto drawn = [](const char* s) { return KV_DEV || (__builtin_strcmp(s, "debug3") != 0 && __builtin_strcmp(s, "collide3") != 0); };
    for (const char* s : all) KV_CHECK(c, compare(dir.c_str(), "cpu", s, 0, 0.0));
    for (const char* s : three) KV_CHECK(c, !drawn(s) || compare(dir.c_str(), "cpu", s, 0, 0.0));
    for (const char* s : all) KV_CHECK(c, compare(dir.c_str(), "vulkan", s, 8, 0.005));
    io_remove_tree(dir.c_str());
    // Every other set of kernels this build has and this CPU runs: the same bytes.
    const rb_cpu::CpuRasterPath* paths[4];
    u32 npaths = rb_cpu::cpu_raster_paths(paths, 4);
    const rb_cpu::CpuRasterPath& first = rb_cpu::cpu_raster_path();
    for (u32 p = 0; p < npaths; ++p) {
        if (paths[p] == &first) continue;
        rb_cpu::cpu_raster_use(*paths[p]);
        KV_INFO("test", "the gallery on the %s kernels", paths[p]->name);
        KV_CHECK(c, io_make_temp_dir("kv-gallery-cpu-path", dir));
        KV_CHECK(c, run(4, argv) == 0);
        for (const char* s : all) KV_CHECK(c, compare(dir.c_str(), "cpu", s, 0, 0.0));
        for (const char* s : three) KV_CHECK(c, !drawn(s) || compare(dir.c_str(), "cpu", s, 0, 0.0));
        io_remove_tree(dir.c_str());
    }
    rb_cpu::cpu_raster_use(first);
    // The 3D scenes at the fast setting: the world at half size, nearest.
    KV_CHECK(c, io_make_temp_dir("kv-gallery-cpu-fast", dir));
    char q0[] = "--cpu-quality", q1[] = "fast";
    char* argv_fast[] = {a0, a1, q0, q1, a2, dir.data(), nullptr};
    KV_CHECK(c, run(6, argv_fast) == 0);
    for (const char* s : three) KV_CHECK(c, !drawn(s) || compare(dir.c_str(), "cpu-fast", s, 0, 0.0));
    io_remove_tree(dir.c_str());
    // The fast path: no game shader runs.
    KV_CHECK(c, io_make_temp_dir("kv-gallery-cpu-none", dir));
    char* argv_none[] = {a0, a1, a3, a4, a2, dir.data(), nullptr};
    KV_CHECK(c, run(6, argv_none) == 0);
    KV_CHECK(c, compare(dir.c_str(), "cpu-none", "shaders", 0, 0.0));
    for (const char* s : all)
        if (strcmp(s, "shaders")) KV_CHECK(c, compare(dir.c_str(), "cpu", s, 0, 0.0));
    io_remove_tree(dir.c_str());
    names_shutdown();
    mem_shutdown();
    return test_report(c, "gallery_tests");
}
