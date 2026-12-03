// The Metal backend's 3D half (render3; docs/design/render3-seam.md). Compiled alone, out
// of the backend's unity file: nothing in the backend refers to it, so a program that does
// not link render3, which calls r3_install and r3_world, links none of it.
//
// renderer-vulkan's render3.cc with Metal's calls. What it keeps: the 3D world
// (korvid/render/world3.h) and the GPU's copy of it, private tables grown by doubling; the
// world target (RGBA16Float) and its depth (Depth32Float, reverse-Z) at the drawable's size;
// the cull's compute pipelines (cull3.metallib), four mesh pipelines (opaque and mask, one-
// and two-sided: mesh3.metallib; the sides are the encoder's cull mode on Metal), the
// composite (composite3.metallib) and, in dev builds, the debug lines (debug3.metallib). The
// core's frame calls frame3 at its points (korvid/render/core/core.h, "the 3D pass"):
//
//   Begin      the draw order made again if it must be; whether a view draws, and its layer
//   Uploads    the rows that changed, copied out of the frame ring in the uploads' blit; the
//              group counts cleared there when a view draws
//   Compute    the view block written; cull, scan, scatter in one serial compute encoder
//   World      the world target's pass: the groups drawn, one indexed indirect draw each
//              (Metal has no multi-draw), the pipeline and cull mode set per pipeline
//   Composite  one triangle into the open pass that draws the world layer; the debug lines
//   Destroy    everything above, nothing in flight
//
// Three things differ in kind from Vulkan, as in the sprite pass: Metal's clip space has y up,
// so the view block's projection is negated in y here (the frustum's planes are the same
// planes); the buffer and texture indices are Slang's, checked against the reflection in dev
// builds; and Metal tracks hazards between encoders, so there are no barriers.
//
// The engine's headers come before Metal's: <os/object.h> defines os_release as a macro,
// which would take korvid/core/os_memory.h's function of the same name (module.mm does the
// same).
#include "korvid/render/world3.h"
#include "korvid/core/pool.h"
#include "renderer_internal.h"
#include "korvid/core/memory.h"
#include <new>
#include <string.h>

namespace kv { namespace rb_mt {

namespace {

constexpr MTLPixelFormat kWorldFormat = MTLPixelFormatRGBA16Float;
constexpr MTLPixelFormat kDepthFormat = MTLPixelFormatDepth32Float;
constexpr u32            kDrawStride  = 5 * sizeof(u32); // MTLDrawIndexedPrimitivesIndirectArguments
static_assert(sizeof(MTLDrawIndexedPrimitivesIndirectArguments) == kDrawStride, "cs_scan writes Vulkan's indexed command, which is Metal's");

// Buffer indices, as Slang numbers render3_common.slangh's tables (in declaration order),
// then mesh3's argument buffer; the vertices at an index Slang leaves free. The composite
// reads the world at texture 0 with its push block at buffer 0; the debug lines are buffers
// 0 to 2, the depth texture 0. A dev build checks these against the reflection.
enum Binding3 : u32 {
    kB3Instances = 0, kB3Materials = 1, kB3Meshes = 2, kB3Groups = 3, kB3DrawOrder = 4, kB3Counts = 5, kB3Starts = 6,
    kB3Ranks = 7, kB3Order = 8, kB3Matrices = 9, kB3Indirect = 10, kB3View = 11, kB3Bindless = 12, kB3Tables = 12,
    kB3Vertices = 30,
};
enum CompositeBinding : u32 { kCompPush = 0 };
enum DebugBinding : u32 { kDebugLines = 0, kDebugView = 1, kDebugPush = 2 };

struct R3 {
    RenderWorld3 world;
    bool ready = false, failed = false;

    // The tables, private; capacities in rows.
    id<MTLBuffer> instances = nil, materials = nil, meshes = nil, groups = nil, draw_order = nil, counts = nil, starts = nil, ranks = nil,
                  order = nil, matrices = nil, indirect = nil, vertices = nil, indices = nil;
    u32           cap_instances = 0, cap_groups = 0, cap_draws = 0, cap_vertices = 0, cap_indices = 0;
    id<MTLBuffer> views[kFramesInFlight] = {}; // shared GpuView3, one per frame in flight
    bool          upload_groups = true, upload_draws = true, upload_all_materials = true;

    id<MTLLibrary>              cull_lib = nil, mesh_lib = nil, composite_lib = nil;
    id<MTLComputePipelineState> cs_cull = nil, cs_scan = nil, cs_scatter = nil;
    id<MTLRenderPipelineState>  pipes[kR3Pipelines] = {};
    id<MTLDepthStencilState>    depth_state = nil; // greater (reverse-Z), written
    id<MTLRenderPipelineState>  composite = nil;   // into the layer's format (the post target has it too)

#if KV_DEV
    id<MTLLibrary>             debug_lib = nil;
    id<MTLRenderPipelineState> debug_pipe = nil;
    bool                       debug_failed = false;
    id<MTLBuffer>              debug_lines[kFramesInFlight] = {}; // shared
#endif

    id<MTLTexture> target = nil, depth = nil; // private
    u32            width = 0, height = 0;
    bool           drawing = false;   // this frame draws a view
    u32            warned_unorm = 0;  // texture slots whose UNORM format was logged (a few)
};

R3* g_r3 = nullptr; // one renderer a process

template <typename T> void drop(T& obj) {
    [obj release];
    obj = nil;
}

// ---- resources ------------------------------------------------------------------------------

bool make_table(Renderer* r, id<MTLBuffer>& b, u64 bytes, const char* name) {
    rb_defer_release(r, b);
    b = rb_buffer(r, (usize)(bytes < 16 ? 16 : bytes), MTLResourceStorageModePrivate, name);
    return b != nil;
}

u32 grown(u32 cap, u32 need, u32 least) {
    u32 c = cap ? cap : least;
    while (c < need) c *= 2;
    return c;
}

// The tables for what the world holds now: grown by doubling, and a grown table uploaded
// whole (its rows are marked dirty again). False on failure: the 3D path is off.
bool fit_tables(Renderer* r, R3& s) {
    RenderWorld3& w = s.world;
    if (w.instances.len > s.cap_instances || !s.instances) {
        s.cap_instances = grown(s.cap_instances, w.instances.len, 1024);
        u64 n = s.cap_instances;
        if (!make_table(r, s.instances, n * sizeof(GpuInstance3), "3d instances") || !make_table(r, s.ranks, n * 4, "3d ranks") ||
            !make_table(r, s.order, n * 4, "3d order") || !make_table(r, s.matrices, n * 48, "3d matrices"))
            return false;
        w.instance_dirty.resize_fill((s.cap_instances + 63) / 64, 0);
        for (u32 i = 0; i < (w.instances.len + 63) / 64; ++i) w.instance_dirty[i] = ~0ull;
    }
    if (w.groups.len > s.cap_groups || !s.groups) {
        s.cap_groups = grown(s.cap_groups, w.groups.len, 256);
        u64 n = s.cap_groups;
        if (!make_table(r, s.groups, n * sizeof(GpuGroup3), "3d groups") || !make_table(r, s.counts, n * 4, "3d counts") ||
            !make_table(r, s.starts, n * 4, "3d starts"))
            return false;
        s.upload_groups = true;
    }
    if (w.draw_order.len > s.cap_draws || !s.draw_order) {
        s.cap_draws = grown(s.cap_draws, w.draw_order.len, 256);
        u64 n = s.cap_draws;
        if (!make_table(r, s.draw_order, n * 4, "3d draw order") || !make_table(r, s.indirect, n * kDrawStride, "3d draws")) return false;
        s.upload_draws = true;
    }
    if (!s.materials) {
        if (!make_table(r, s.materials, (u64)kR3MaxMaterials * sizeof(GpuMaterial3), "3d materials") ||
            !make_table(r, s.meshes, (u64)kR3MaxMeshes * sizeof(GpuMesh3), "3d meshes"))
            return false;
    }
    if (w.vertices.len > s.cap_vertices || !s.vertices) {
        s.cap_vertices = grown(s.cap_vertices, w.vertices.len, 4096);
        if (!make_table(r, s.vertices, (u64)s.cap_vertices * sizeof(Vertex3), "3d vertices")) return false;
        w.vertices_dirty_a = 0;
        w.vertices_dirty_b = w.vertices.len;
    }
    if (w.indices.len > s.cap_indices || !s.indices) {
        s.cap_indices = grown(s.cap_indices, w.indices.len, 8192);
        if (!make_table(r, s.indices, (u64)s.cap_indices * 4, "3d indices")) return false;
        w.indices_dirty_a = 0;
        w.indices_dirty_b = w.indices.len;
    }
    return true;
}

id<MTLTexture> make_image(Renderer* r, MTLPixelFormat format, u32 width, u32 height, const char* name) {
    id<MTLTexture> t = nil;
    @autoreleasepool {
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
        d.usage       = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        t = [r->device newTextureWithDescriptor:d];
    }
    if (!t) { KV_ERROR("metal", "cannot make the %ux%u %s", width, height, name); return nil; }
    t.label = @(name);
    return t;
}

// The targets for an output of this size: made again when it moved.
bool fit_targets(Renderer* r, R3& s, u32 width, u32 height) {
    if (s.target && s.width == width && s.height == height) return true;
    rb_defer_release(r, s.target);
    rb_defer_release(r, s.depth);
    s.target = make_image(r, kWorldFormat, width, height, "world3 target");
    s.depth  = make_image(r, kDepthFormat, width, height, "world3 depth");
    if (!s.target || !s.depth) return false;
    s.width  = width;
    s.height = height;
    KV_INFO("metal", "world3 target %ux%u", width, height);
    return true;
}

// ---- pipelines ------------------------------------------------------------------------------

bool make_compute(Renderer* r, R3& s, const char* entry, id<MTLComputePipelineState>* out) {
    @autoreleasepool {
        id<MTLFunction> fn = [[s.cull_lib newFunctionWithName:@(entry)] autorelease];
        if (!fn) { KV_ERROR("metal", "cull3.metallib has no %s", entry); return false; }
        MTLComputePipelineDescriptor* d = [[MTLComputePipelineDescriptor new] autorelease];
        d.label           = @(entry);
        d.computeFunction = fn;
        NSError* err = nil;
        *out = [r->device newComputePipelineStateWithDescriptor:d options:MTLPipelineOptionNone reflection:nil error:&err];
        if (!*out) { KV_ERROR("metal", "compute pipeline %s: %s", entry, err ? err.localizedDescription.UTF8String : "?"); return false; }
    }
    if ((*out).maxTotalThreadsPerThreadgroup < kR3Group) {
        KV_ERROR("metal", "%s runs at most %lu threads a group; the cull needs %u", entry, (unsigned long)(*out).maxTotalThreadsPerThreadgroup, kR3Group);
        return false;
    }
    return true;
}

// A render pipeline from a library's two functions. A mesh pipeline takes Vertex3s at
// kB3Vertices and draws into the world target with its depth; the others into the layer's
// format, blended premultiplied (the composite) or by alpha (the debug lines).
enum class Blend3 { None, Premultiplied, Alpha };
id<MTLRenderPipelineState> make_graphics(Renderer* r, id<MTLLibrary> lib, const char* vs, const char* fs, bool mesh, Blend3 blend, const char* label) {
    @autoreleasepool {
        id<MTLFunction> v = [[lib newFunctionWithName:@(vs)] autorelease];
        id<MTLFunction> f = [[lib newFunctionWithName:@(fs)] autorelease];
        if (!v || !f) { KV_ERROR("metal", "pipeline %s: the library has no %s or %s", label, vs, fs); return nil; }
        MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor new] autorelease];
        d.label            = @(label);
        d.vertexFunction   = v;
        d.fragmentFunction = f;
        if (mesh) {
            MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
            const MTLVertexFormat formats[4] = {MTLVertexFormatFloat3, MTLVertexFormatFloat3, MTLVertexFormatFloat2, MTLVertexFormatFloat4};
            const NSUInteger offsets[4] = {0, 12, 24, 32};
            for (u32 i = 0; i < 4; ++i) {
                vd.attributes[i].format      = formats[i];
                vd.attributes[i].offset      = offsets[i];
                vd.attributes[i].bufferIndex = kB3Vertices;
            }
            vd.layouts[kB3Vertices].stride       = sizeof(Vertex3);
            vd.layouts[kB3Vertices].stepFunction = MTLVertexStepFunctionPerVertex;
            d.vertexDescriptor = vd;
            d.colorAttachments[0].pixelFormat = kWorldFormat;
            d.depthAttachmentPixelFormat      = kDepthFormat;
        } else {
            d.colorAttachments[0].pixelFormat = r->layer.pixelFormat;
        }
        MTLRenderPipelineColorAttachmentDescriptor* c = d.colorAttachments[0];
        if (blend != Blend3::None) {
            c.blendingEnabled             = YES;
            c.sourceRGBBlendFactor        = blend == Blend3::Premultiplied ? MTLBlendFactorOne : MTLBlendFactorSourceAlpha;
            c.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
            c.rgbBlendOperation           = MTLBlendOperationAdd;
            c.sourceAlphaBlendFactor      = MTLBlendFactorOne;
            c.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            c.alphaBlendOperation         = MTLBlendOperationAdd;
        }
        NSError* err = nil;
        id<MTLRenderPipelineState> p = [r->device newRenderPipelineStateWithDescriptor:d error:&err];
        if (!p) KV_ERROR("metal", "pipeline %s: %s", label, err ? err.localizedDescription.UTF8String : "?");
        return p;
    }
}

bool check_bindings(Renderer* r) {
#if KV_DEV || KV_DEBUG
    static const MtExpected tables[] = {
        {"gInstances", kB3Instances}, {"gMaterials3", kB3Materials}, {"gMeshes", kB3Meshes}, {"gGroups", kB3Groups},
        {"gDrawOrder", kB3DrawOrder}, {"gCounts", kB3Counts},        {"gStarts", kB3Starts}, {"gRanks", kB3Ranks},
        {"gOrder", kB3Order},         {"gMatrices", kB3Matrices},    {"gIndirect", kB3Indirect}, {"gView", kB3View},
        {"gBindless", kB3Bindless},
    };
    static const MtExpected composite[] = {{"gPush3", kCompPush}};
    return rb_check_bindings(r, "cull3", tables, kB3Tables) && rb_check_bindings(r, "mesh3", tables, KV_COUNTOF(tables)) &&
           rb_check_bindings(r, "composite3", composite, KV_COUNTOF(composite));
#else
    (void)r;
    return true;
#endif
}

bool make_pipelines(Renderer* r, R3& s) {
    if (!rb_load_library(r, "cull3", &s.cull_lib) || !rb_load_library(r, "mesh3", &s.mesh_lib) ||
        !rb_load_library(r, "composite3", &s.composite_lib) || !check_bindings(r))
        return false;
    if (!make_compute(r, s, "cs_cull", &s.cs_cull) || !make_compute(r, s, "cs_scan", &s.cs_scan) || !make_compute(r, s, "cs_scatter", &s.cs_scatter))
        return false;
    // Two pipelines here where Vulkan has four: the sides are the encoder's cull mode.
    static const char* const names[kR3Pipelines] = {"mesh3 opaque", "mesh3 opaque two-sided", "mesh3 mask", "mesh3 mask two-sided"};
    for (u32 p = 0; p < kR3Pipelines; ++p) {
        if (p & 1) { s.pipes[p] = [s.pipes[p - 1] retain]; continue; }
        s.pipes[p] = make_graphics(r, s.mesh_lib, "vs_mesh", p >= 2 ? "fs_mask" : "fs_opaque", true, Blend3::None, names[p]);
        if (!s.pipes[p]) return false;
    }
    s.composite = make_graphics(r, s.composite_lib, "vs_composite", "fs_composite", false, Blend3::Premultiplied, "composite3");
    if (!s.composite) return false;
    @autoreleasepool {
        MTLDepthStencilDescriptor* d = [[MTLDepthStencilDescriptor new] autorelease];
        d.depthCompareFunction = MTLCompareFunctionGreater; // reverse-Z: nearer is greater
        d.depthWriteEnabled    = YES;
        d.label                = @"world3 depth";
        s.depth_state = [r->device newDepthStencilStateWithDescriptor:d];
    }
    return s.depth_state != nil;
}

bool make_ready(Renderer* r, R3& s) {
    if (s.ready || s.failed) return s.ready;
    s.failed = true;
    if (!make_pipelines(r, s)) { KV_ERROR("metal", "the 3D path could not be made: no 3D view is drawn"); return false; }
    for (u32 i = 0; i < kFramesInFlight; ++i)
        if (!(s.views[i] = rb_buffer(r, sizeof(GpuView3), MTLResourceStorageModeShared, "3d view"))) return false;
    s.failed = false;
    s.ready = true;
    return true;
}

// Nothing in flight.
void destroy_now(R3& s) {
    id* objs[] = {&s.instances, &s.materials, &s.meshes, &s.groups, &s.draw_order, &s.counts, &s.starts, &s.ranks, &s.order,
                  &s.matrices, &s.indirect, &s.vertices, &s.indices, &s.cull_lib, &s.mesh_lib, &s.composite_lib, &s.cs_cull,
                  &s.cs_scan, &s.cs_scatter, &s.depth_state, &s.composite, &s.target, &s.depth};
    for (id* o : objs) drop(*o);
    for (id<MTLBuffer>& b : s.views) drop(b);
    for (id<MTLRenderPipelineState>& p : s.pipes) drop(p);
#if KV_DEV
    drop(s.debug_lib);
    drop(s.debug_pipe);
    for (id<MTLBuffer>& b : s.debug_lines) drop(b);
#endif
}

// ---- the frame ------------------------------------------------------------------------------

// Stages `bytes` from `src` into `dst` at `offset` through the frame ring, in the uploads'
// blit. False when the ring could not hold it.
bool copy_in(Renderer* r, FrameInFlight& f, id<MTLBuffer> dst, u64 offset, const void* src, u64 bytes) {
    if (!bytes) return true;
    RingSpan span = rc_ring_alloc(r, bytes, 16);
    if (!span.ptr) return false;
    memcpy(span.ptr, src, bytes);
    [f.blit copyFromBuffer:span.buffer sourceOffset:(NSUInteger)span.offset toBuffer:dst destinationOffset:(NSUInteger)offset size:(NSUInteger)bytes];
    return true;
}

u32 material_slot(Renderer* r, R3& s, const Material3Desc& m) {
    if (m.base_color_texture.is_null()) return 0;
    u32 slot = renderer_texture_slot(r, m.base_color_texture);
    if (slot && r->textures.is_alive(slot) && r->textures.items[slot].format == TextureFormat::RGBA8_UNORM && s.warned_unorm < 8) {
        ++s.warned_unorm;
        KV_WARN("metal", "texture '%s' is in a color slot but RGBA8_UNORM: read as it is, not decoded from sRGB", name_str(r->textures.items[slot].name));
    }
    return slot;
}

// Inside the uploads' blit (f.blit): Metal orders these copies after the frame before's
// reads of the tables, and the cull after them.
void uploads(Renderer* r, R3& s, FrameInFlight& f) {
    RenderWorld3& w = s.world;
    id<MTLBlitCommandEncoder> blit = f.blit;
    bool ok = true;
    auto stage = [&](id<MTLBuffer> dst, u64 offset, u64 bytes, auto&& fill) {
        RingSpan span = rc_ring_alloc(r, bytes, 16);
        if (!span.ptr) { ok = false; return; }
        fill(span.ptr);
        [blit copyFromBuffer:span.buffer sourceOffset:(NSUInteger)span.offset toBuffer:dst destinationOffset:(NSUInteger)offset size:(NSUInteger)bytes];
    };
    u32 rows = rw_dirty_runs(w.instance_dirty, w.instances.len, 32, [&](u32 a, u32 b) {
        stage(s.instances, (u64)a * sizeof(GpuInstance3), (u64)(b - a) * sizeof(GpuInstance3),
              [&](void* p) { rw3_stage_instances(w, a, b, (GpuInstance3*)p); });
    });
    w.rows_uploaded += rows;
    KV_COUNTER("3d rows uploaded", rows);
    if (s.upload_all_materials) {
        for (u32 i = 0; i < w.materials.len; ++i) {
            u32 word = i / 64;
            if (word >= w.material_dirty.len) w.material_dirty.resize_fill(word + 1, 0);
            w.material_dirty[word] |= 1ull << (i % 64);
        }
        s.upload_all_materials = false;
    }
    rw_dirty_runs(w.material_dirty, w.materials.len, 8, [&](u32 a, u32 b) {
        stage(s.materials, (u64)a * sizeof(GpuMaterial3), (u64)(b - a) * sizeof(GpuMaterial3), [&](void* p) {
            GpuMaterial3* dst = (GpuMaterial3*)p;
            for (u32 i = a; i < b; ++i) {
                u32 slot = w.materials.is_alive(i) ? material_slot(r, s, w.materials.items[i].desc) : 0;
                rw3_material_row(w, i, slot, dst[i - a]);
            }
        });
    });
    rw_dirty_runs(w.mesh_dirty, w.meshes.len, 8, [&](u32 a, u32 b) {
        stage(s.meshes, (u64)a * sizeof(GpuMesh3), (u64)(b - a) * sizeof(GpuMesh3), [&](void* p) {
            for (u32 i = a; i < b; ++i) rw3_mesh_row(w, i, ((GpuMesh3*)p)[i - a]);
        });
    });
    if (w.groups_dirty || s.upload_groups) {
        if (w.groups.len)
            stage(s.groups, 0, (u64)w.groups.len * sizeof(GpuGroup3), [&](void* p) {
                for (u32 g = 0; g < w.groups.len; ++g) rw3_group_row(w, g, ((GpuGroup3*)p)[g]);
            });
        w.groups_dirty = s.upload_groups = false;
    }
    if (s.upload_draws) {
        ok &= copy_in(r, f, s.draw_order, 0, w.draw_order.data, (u64)w.draw_order.len * 4);
        s.upload_draws = false;
    }
    if (w.vertices_dirty_a != w.vertices_dirty_b) {
        ok &= copy_in(r, f, s.vertices, (u64)w.vertices_dirty_a * sizeof(Vertex3), &w.vertices[w.vertices_dirty_a],
                      (u64)(w.vertices_dirty_b - w.vertices_dirty_a) * sizeof(Vertex3));
        w.vertices_dirty_a = w.vertices_dirty_b = 0;
    }
    if (w.indices_dirty_a != w.indices_dirty_b) {
        ok &= copy_in(r, f, s.indices, (u64)w.indices_dirty_a * 4, &w.indices[w.indices_dirty_a], (u64)(w.indices_dirty_b - w.indices_dirty_a) * 4);
        w.indices_dirty_a = w.indices_dirty_b = 0;
    }
    if (!ok) KV_ERROR("metal", "the frame ring could not hold the 3D uploads: some rows are a frame late");
    // The groups' visible counts start at zero for this frame's cull.
    if (s.drawing) [blit fillBuffer:s.counts range:NSMakeRange(0, (NSUInteger)s.cap_groups * 4) value:0];
}

void bind_tables(R3& s, u32 fi, id<MTLComputeCommandEncoder> enc) {
    id<MTLBuffer> bound[kB3Tables] = {s.instances, s.materials, s.meshes, s.groups, s.draw_order, s.counts,
                                      s.starts, s.ranks, s.order, s.matrices, s.indirect, s.views[fi]};
    NSUInteger offsets[kB3Tables] = {};
    [enc setBuffers:bound offsets:offsets withRange:NSMakeRange(0, kB3Tables)];
}

void compute(Renderer* r, R3& s, FrameInFlight& f, const RenderView& view) {
    RenderWorld3& w = s.world;
    u32 fi = (u32)(&f - r->frames);
    GpuView3 block;
    rw3_view_block(w, (f32)f.width / (f32)(f.height ? f.height : 1), view.alpha, block);
    for (u32 c = 0; c < 4; ++c) block.view_proj[c * 4 + 1] = -block.view_proj[c * 4 + 1]; // Metal's clip space: y up
    memcpy(s.views[fi].contents, &block, sizeof block);

    MTLComputePassDescriptor* cp = [MTLComputePassDescriptor computePassDescriptor];
    cp.dispatchType = MTLDispatchTypeSerial; // in order, each dispatch's writes seen by the next
    id<MTLComputeCommandEncoder> enc = [f.rec computeCommandEncoderWithDescriptor:cp];
    enc.label = @"cull3";
    bind_tables(s, fi, enc);
    u32 blocks = (w.instances.len + kR3Group - 1) / kR3Group;
    const MTLSize group = MTLSizeMake(kR3Group, 1, 1);
    if (blocks) {
        [enc setComputePipelineState:s.cs_cull];
        [enc dispatchThreadgroups:MTLSizeMake(blocks, 1, 1) threadsPerThreadgroup:group];
    }
    [enc setComputePipelineState:s.cs_scan];
    [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    if (blocks) {
        [enc setComputePipelineState:s.cs_scatter];
        [enc dispatchThreadgroups:MTLSizeMake(blocks, 1, 1) threadsPerThreadgroup:group];
    }
    [enc endEncoding];
}

void world_pass(Renderer* r, R3& s, FrameInFlight& f) {
    RenderWorld3& w = s.world;
    u32 fi = (u32)(&f - r->frames);
    const View3& v = w.view;
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture     = s.target;
    rp.colorAttachments[0].loadAction  = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor  = v.clear ? MTLClearColorMake(v.clear_color.r, v.clear_color.g, v.clear_color.b, v.clear_color.a)
                                                 : MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
    rp.depthAttachment.texture     = s.depth;
    rp.depthAttachment.loadAction  = MTLLoadActionClear;
    rp.depthAttachment.storeAction = MTLStoreActionStore; // debug3 tests against it after the composite
    rp.depthAttachment.clearDepth  = 0.0;                 // reverse-Z: far
    id<MTLRenderCommandEncoder> enc = [f.rec renderCommandEncoderWithDescriptor:rp];
    enc.label = @"world3";
    [enc setViewport:(MTLViewport){0.0, 0.0, (double)s.width, (double)s.height, 0.0, 1.0}];
    u32 draws = 0;
    if (w.draw_order.len) {
        id<MTLBuffer> bound[kB3Tables + 1] = {s.instances, s.materials, s.meshes, s.groups, s.draw_order, s.counts, s.starts,
                                              s.ranks, s.order, s.matrices, s.indirect, s.views[fi], f.bindless};
        NSUInteger offsets[kB3Tables + 1] = {};
        [enc setVertexBuffers:bound offsets:offsets withRange:NSMakeRange(0, kB3Tables + 1)];
        [enc setFragmentBuffers:bound offsets:offsets withRange:NSMakeRange(0, kB3Tables + 1)];
        [enc setVertexBuffer:s.vertices offset:0 atIndex:kB3Vertices];
        [enc setDepthStencilState:s.depth_state];
        // The triangles are counter-clockwise seen from the front (types3.h), and with y up
        // in clip space they stay so in Metal's window.
        [enc setFrontFacingWinding:MTLWindingCounterClockwise];
        rb_use_textures(r, enc);
        for (u32 p = 0; p < kR3Pipelines; ++p) {
            if (!w.pipeline_count[p]) continue;
            [enc setRenderPipelineState:s.pipes[p]];
            [enc setCullMode:(p & 1) ? MTLCullModeNone : MTLCullModeBack];
            u32 first = w.pipeline_first[p], n = w.pipeline_count[p];
            for (u32 k = first; k < first + n; ++k, ++draws)
                [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt32 indexBuffer:s.indices indexBufferOffset:0
                            indirectBuffer:s.indirect indirectBufferOffset:(NSUInteger)k * kDrawStride];
        }
    }
    KV_COUNTER("3d indirect draws", draws);
    [enc endEncoding];
}

#if KV_DEV
// The debug lines' pipeline, on first use.
bool fit_debug(Renderer* r, R3& s) {
    if (s.debug_pipe) return true;
    if (s.debug_failed) return false;
    s.debug_failed = true;
    if (!rb_load_library(r, "debug3", &s.debug_lib)) return false;
    static const MtExpected debug[] = {{"gLines", kDebugLines}, {"gView", kDebugView}, {"gPushD", kDebugPush}};
    if (!rb_check_bindings(r, "debug3", debug, KV_COUNTOF(debug))) return false;
    s.debug_pipe = make_graphics(r, s.debug_lib, "vs_debug", "fs_debug", false, Blend3::Alpha, "debug3");
    s.debug_failed = s.debug_pipe == nil;
    return s.debug_pipe != nil;
}

// The lines debug3 handed over, after the composite, in the same pass. Then forgotten.
void debug_lines(Renderer* r, R3& s, FrameInFlight& f) {
    Array<DebugLine3>& lines = s.world.debug_lines;
    if (!lines.len) return;
    u32 fi = (u32)(&f - r->frames);
    usize bytes = (usize)lines.len * sizeof(DebugLine3);
    if (!fit_debug(r, s)) { lines.clear(); return; }
    id<MTLBuffer>& lb = s.debug_lines[fi];
    if (!lb || lb.length < bytes) {
        rb_defer_release(r, lb);
        lb = rb_buffer(r, bytes < 64 * 1024 ? 64 * 1024 : bytes * 2, MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined, "debug3 lines");
        if (!lb) { lines.clear(); return; }
    }
    memcpy(lb.contents, lines.data, bytes);
    struct { f32 w, h, scale, pad; } push{(f32)f.width, (f32)f.height, (f32)s.width / (f32)(f.width ? f.width : 1), 0.0f};
    id<MTLRenderCommandEncoder> enc = f.enc;
    [enc pushDebugGroup:@"debug3"];
    [enc setRenderPipelineState:s.debug_pipe];
    [enc setVertexBuffer:lb offset:0 atIndex:kDebugLines];
    [enc setVertexBuffer:s.views[fi] offset:0 atIndex:kDebugView];
    [enc setVertexBytes:&push length:sizeof push atIndex:kDebugPush];
    [enc setFragmentBytes:&push length:sizeof push atIndex:kDebugPush];
    [enc setFragmentTexture:s.depth atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:lines.len];
    [enc popDebugGroup];
    lines.clear();
}
#endif

// One triangle into the open pass (the window's, or the post pass's world target, the same
// size). The sprites bind theirs again after it.
void composite(Renderer*, R3& s, FrameInFlight& f) {
    struct { f32 exposure; u32 tonemap; f32 scale; u32 pad; } push{s.world.view.exposure, (u32)s.world.view.tonemap, 1.0f, 0};
    id<MTLRenderCommandEncoder> enc = f.enc;
    [enc pushDebugGroup:@"composite3"];
    [enc setViewport:(MTLViewport){0.0, 0.0, (double)f.width, (double)f.height, 0.0, 1.0}];
    [enc setRenderPipelineState:s.composite];
    [enc setFragmentBytes:&push length:sizeof push atIndex:kCompPush];
    [enc setFragmentTexture:s.target atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc popDebugGroup];
}

bool frame3(Renderer* r, FrameInFlight* f, const RenderView& view, Rc3Point at, i32* layer) {
    R3* s = g_r3;
    if (!s) return false;
    switch (at) {
    case Rc3Point::Destroy:
        destroy_now(*s);
        rw3_free(s->world);
        s->~R3();
        free_in(r->general, s, sizeof(R3));
        g_r3 = nullptr;
        return false;
    case Rc3Point::Begin: {
        if (s->world.draws_dirty) s->upload_draws = true; // made again below: uploaded with the rows
        rw3_frame(s->world);
        s->drawing = false;
        if (!make_ready(r, *s) || !fit_tables(r, *s)) return false;
        if (!s->world.has_view || !f->have_image) {
#if KV_DEV
            s->world.debug_lines.clear(); // no view to draw them in
#endif
            return false;
        }
        if (!fit_targets(r, *s, f->width, f->height)) return false;
        s->drawing = true;
        *layer = s->world.view.layer;
        return true;
    }
    case Rc3Point::Uploads:
        if (s->ready) uploads(r, *s, *f);
        return false;
    case Rc3Point::Compute:
        if (s->drawing) compute(r, *s, *f, view);
        return false;
    case Rc3Point::World:
        if (s->drawing) world_pass(r, *s, *f);
        return false;
    case Rc3Point::Composite:
        if (s->drawing) {
            composite(r, *s, *f);
#if KV_DEV
            debug_lines(r, *s, *f);
#endif
        }
        return false;
    }
    return false;
}

} // namespace

void r3_install() { rc_hook3 = &frame3; }

bool r3_supported() { return true; }

RenderWorld3* r3_world(Renderer* r) {
    if (g_r3) return &g_r3->world;
    r3_install();
    void* p = alloc_in(r->general, sizeof(R3), alignof(R3));
    if (!p) return nullptr;
    g_r3 = new (p) R3();
    if (!rw3_init(g_r3->world, r->general)) { KV_ERROR("metal", "the 3D world could not be made"); return nullptr; }
    g_r3->world.frames_in_flight = kFramesInFlight;
    return &g_r3->world;
}

} } // namespace kv::rb_mt
