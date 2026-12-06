// The Metal backend's 3D half (render3; docs/design/render3-seam.md). Compiled alone, out
// of the backend's unity file: nothing in the backend refers to it, so a program that does
// not link render3, which calls r3_install and r3_world, links none of it.
//
// renderer-vulkan's render3.cc with Metal's calls: 3D slices 1 to 5.
// What it keeps: the 3D world (korvid/render/world3.h) and the GPU's copy of it, private
// tables grown by doubling; the world target (RGBA16Float) and its depth with a stencil beside
// it (Depth32Float_Stencil8, reverse-Z; the stencil's bit 0 marks what takes no decals) at the
// drawable's size, with multisampled twins under MSAA; the compute pipelines of the cull
// (cull3.metallib) and the blended list's sort (blend3.metallib); the mesh pipelines (opaque
// and mask, for each vertex format: mesh3.metallib; the sides are the encoder's cull mode on
// Metal, so the two-sided ones are the one-sided ones again), the blended pipeline and the
// decals' two (mesh3.metallib too), the sky and the rectangle clear (sky3.metallib), the
// composite (composite3.metallib) and, in dev builds, the debug lines (debug3.metallib). The
// core's frame calls frame3 at its points (korvid/render/core/core.h, "the 3D pass"):
//
//   Begin      the draw order made again if it must be; whether a view draws, and its layer
//   Uploads    the rows that changed, copied out of the frame ring in the uploads' blit
//   World      the frame's particles, decals and joint matrices written; then for each view in
//              turn (3D slice 5): its view block and light table written, its counts cleared
//              (a blit), cull, scan, scatter and the blended list's keys, sort and draws (one
//              serial compute encoder); then a pass over its rectangle of the world target: its
//              groups, one indexed indirect draw each (Metal has no multi-draw), the pipeline,
//              cull mode and stencil reference set per run; then the decals, the sky where
//              nothing was, and the blended list, a draw a slot. When something reads the
//              opaque's depth (soft particles, decals), the pass is two: the groups, then the
//              rest, the depth sampled
//   Composite  a triangle a view at the world layer asked for, scissored to its rectangle,
//              into the open pass that draws that layer; then its debug lines
//   Destroy    everything above, nothing in flight
//
// What differs in kind from Vulkan, as in the sprite pass:
//   - Metal's clip space has y up: the view block's projection is negated in y here, and the
//     second column of its inverse with it (the sky's directions, the soft particles' and the
//     decals' surfaces); the frustum's planes are the same planes.
//   - The buffer and texture indices are Slang's, checked against the reflection in dev
//     builds. They are Vulkan's binding numbers up to 27: the materials' 54 samplers, more than
//     a stage may bind, are an argument buffer at binding 12's index (render3_common.slangh);
//     the bindless set is 28, the decals 29 and the vertex input 30, every index a stage has.
//   - Metal tracks hazards between encoders, so there are no barriers. The views share the
//     cull's tables: each view's cull is ordered after the draws before it that read them.
//   - [[vertex_id]] includes the base vertex: mesh3 reads the skin stream at it as it is.
//   - A pass clears, keeps or drops a whole attachment: it has no render area. One view over
//     the whole target clears as its pass begins; views that share the target are cleared
//     whole once (a pass with no draws), each loads it, and a view with a clear of its own (or
//     over the one before, its depth) draws sky3's fs_clear under its scissor. Each of their
//     passes stores what it drew, samples too, since a resolve writes the whole target.
//   - The samples resolve as a pass stores: the color's average, the depth's maximum (the
//     nearest, reverse-Z) for the decals, the soft particles and debug3's lines.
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
constexpr MTLPixelFormat kDepthFormat = MTLPixelFormatDepth32Float_Stencil8; // every Apple GPU draws into it and samples its depth
constexpr u32            kDrawStride  = 5 * sizeof(u32); // MTLDrawIndexedPrimitivesIndirectArguments
constexpr u32            kBlendStride = 4 * sizeof(u32); // MTLDrawPrimitivesIndirectArguments
static_assert(sizeof(Vertex3Q) == 28, "mesh3's quantized vertex layout");
static_assert(sizeof(MTLDrawIndexedPrimitivesIndirectArguments) == kDrawStride, "cs_scan writes Vulkan's indexed command, which is Metal's");
static_assert(sizeof(MTLDrawPrimitivesIndirectArguments) == kBlendStride, "cs_blend_draws writes Vulkan's command, which is Metal's");

// Buffer indices, as Slang numbers render3_common.slangh's tables (in declaration order: the
// materials' samplers an argument buffer among them), then render3_textures.slangh's argument
// buffer (blend3's push block in its place, sky3's clear color after it); mesh3's decals; the
// vertices at the last index. The opaque's depth is texture 0. The composite reads the world at
// texture 0 with its push block at buffer 0; the debug lines are buffers 0 to 2, the depth
// texture 0. A dev build checks these against the reflection.
enum Binding3 : u32 {
    kB3Instances = 0, kB3Materials = 1, kB3Meshes = 2, kB3Groups = 3, kB3DrawOrder = 4, kB3Counts = 5, kB3Starts = 6,
    kB3Ranks = 7, kB3Order = 8, kB3Matrices = 9, kB3Indirect = 10, kB3View = 11, kB3Samplers = 12, kB3Lights = 13,
    kB3InstanceLights = 14, kB3Palette = 15, kB3Skin = 16, kB3Blended = 17, kB3BlendKeys = 18, kB3BlendOrder = 19,
    kB3BlendDraws = 20, kB3Indices = 21, kB3Vertices3 = 22, kB3Vertices3Q = 23, kB3Billboards = 24, kB3Particles = 25,
    kB3ParticleRuns = 26, kB3ParticleItems = 27, kB3Tables = 28, kB3Bindless = 28, kB3BlendPush = 28, kB3Clear = 29,
    kB3Decals = 29, kB3Vertices = 30,
};
enum Texture3 : u32 { kT3Depth = 0 };
enum CompositeBinding : u32 { kCompPush = 0 };
enum DebugBinding : u32 { kDebugLines = 0, kDebugView = 1, kDebugPush = 2 };

struct R3 {
    RenderWorld3 world;
    bool ready = false, failed = false;

    // The tables, private; capacities in rows.
    id<MTLBuffer> instances = nil, materials = nil, meshes = nil, groups = nil, draw_order = nil, counts = nil, starts = nil, ranks = nil,
                  order = nil, matrices = nil, indirect = nil, vertices = nil, indices = nil, qvertices = nil;
    id<MTLBuffer> instance_lights = nil; // uint4 a row: the cull's four point lights
    id<MTLBuffer> qskin = nil;           // the skin stream beside the quantized vertices, a uint2 each
    id<MTLBuffer> billboards = nil;      // GpuBillboard3 a row, beside the instances (3D slice 5)
    u32           cap_instances = 0, cap_groups = 0, cap_draws = 0, cap_vertices = 0, cap_indices = 0, cap_qvertices = 0;
    id<MTLBuffer> views[kFramesInFlight][kR3MaxViews]  = {}; // shared GpuView3, one a view
    id<MTLBuffer> lights[kFramesInFlight][kR3MaxViews] = {}; // shared GpuLight3 table, kR3MaxLights rows, one a view (its mask)
    id<MTLBuffer> palettes[kFramesInFlight] = {};            // shared: joint matrices (3D slice 4), kR3MaxPalette rows of three float4
    // Blending (3D slice 5): the blended list, a view's (key, slot) pairs, the sorted rows and
    // their draws; private, the list's slots.
    id<MTLBuffer> blended = nil, blend_keys = nil, blend_order = nil, blend_draws = nil;
    u32           cap_blended = 0;
    u64           blended_uploaded = ~0ull; // the world's blended_version last uploaded
    // The frame's particles, their runs and their items, and its decals (3D slice 5): shared, a
    // set a frame in flight, written whole each frame; capacities in rows, grown by doubling.
    id<MTLBuffer> particles[kFramesInFlight] = {}, particle_runs[kFramesInFlight] = {}, particle_items[kFramesInFlight] = {};
    id<MTLBuffer> decals[kFramesInFlight] = {};
    u32           cap_particles[kFramesInFlight] = {}, cap_runs[kFramesInFlight] = {}, cap_items[kFramesInFlight] = {};
    u32           cap_decals[kFramesInFlight] = {};
    bool          upload_groups = true, upload_draws = true, upload_all_materials = true;

    // The materials' samplers, in rw3_sampler_of's order, and the argument buffer of their ids.
    id<MTLSamplerState> samplers[kR3Samplers] = {};
    id<MTLBuffer>       sampler_set = nil;

    id<MTLLibrary>              cull_lib = nil, blend_lib = nil, mesh_lib = nil, sky_lib = nil, composite_lib = nil;
    id<MTLComputePipelineState> cs_cull = nil, cs_scan = nil, cs_scatter = nil;
    id<MTLComputePipelineState> cs_blend_keys = nil, cs_blend_sort = nil, cs_blend_draws = nil;
    id<MTLRenderPipelineState>  pipes[kR3Pipelines] = {};
    id<MTLRenderPipelineState>  sky = nil;
    id<MTLRenderPipelineState>  blend = nil;                       // every blended item, in the sorted order
    id<MTLRenderPipelineState>  decal_mul = nil, decal_alpha = nil; // the decals' two blends
    id<MTLRenderPipelineState>  clear_color = nil, clear_depth = nil; // a view's rectangle: color, depth and stencil; or the last two
    id<MTLDepthStencilState>    depth_state = nil;  // greater (reverse-Z), written; the stencil's bit 0 the reference
    id<MTLDepthStencilState>    sky_depth = nil;    // equal to the clear, not written
    id<MTLDepthStencilState>    blend_depth = nil;  // greater, not written
    id<MTLDepthStencilState>    decal_depth = nil;  // not tested, not written; the stencil's bit 0 equal to 0
    id<MTLDepthStencilState>    clear_state = nil;  // always, written; the stencil 0
    id<MTLRenderPipelineState>  composite = nil;    // into the layer's format (the post target has it too)

#if KV_DEV
    id<MTLLibrary>             debug_lib = nil;
    id<MTLRenderPipelineState> debug_pipe = nil;
    bool                       debug_failed = false;
    id<MTLBuffer>              debug_lines[kFramesInFlight] = {}; // shared
#endif

    id<MTLTexture> target = nil, depth = nil;       // private, single-sampled: what the composite, the depth's readers and debug3 read
    id<MTLTexture> ms_target = nil, ms_depth = nil; // private, resolved into the two above; none at 1 sample
    // A texel of depth texture 0 names when no view reads the opaque's (3D slice 5): the blended
    // fragment declares it, so it must name a texture.
    id<MTLTexture> blank_depth = nil;
    bool           depth_read = false; // this frame's passes are split around a read of the depth
    u32            samples = 1;        // the world pipelines' and the multisampled images' count
    u32            width = 0, height = 0;
    bool           drawing = false;    // this frame draws a view
    ViewPixels3    rects[kR3MaxViews] = {}; // this frame's views' rectangles in the target
    u32            warned_unorm = 0;   // texture slots whose UNORM format was logged (a few)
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
            !make_table(r, s.order, n * 4, "3d order") || !make_table(r, s.matrices, n * 48, "3d matrices") ||
            !make_table(r, s.instance_lights, n * 16, "3d instance lights") ||
            !make_table(r, s.billboards, n * sizeof(GpuBillboard3), "3d billboards"))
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
    if (rw3_blend_items(w) > s.cap_blended || !s.blended) {
        s.cap_blended = grown(s.cap_blended, rw3_blend_items(w), 64);
        u64 n = s.cap_blended;
        if (!make_table(r, s.blended, n * 4, "3d blended") || !make_table(r, s.blend_keys, n * 8, "3d blend keys") ||
            !make_table(r, s.blend_order, n * 4, "3d blend order") || !make_table(r, s.blend_draws, n * kBlendStride, "3d blend draws"))
            return false;
        s.blended_uploaded = ~0ull;
    }
    if (w.vertices.len > s.cap_vertices || !s.vertices) {
        s.cap_vertices = grown(s.cap_vertices, w.vertices.len, 4096);
        if (!make_table(r, s.vertices, (u64)s.cap_vertices * sizeof(Vertex3), "3d vertices")) return false;
        w.vertices_dirty_a = 0;
        w.vertices_dirty_b = w.vertices.len;
    }
    if (w.qvertices.len > s.cap_qvertices || !s.qvertices) {
        s.cap_qvertices = grown(s.cap_qvertices, w.qvertices.len, 4096);
        if (!make_table(r, s.qvertices, (u64)s.cap_qvertices * sizeof(Vertex3Q), "3d quantized vertices") ||
            !make_table(r, s.qskin, (u64)s.cap_qvertices * sizeof(SkinVertex3), "3d skin stream"))
            return false;
        if (w.skinned_meshes) { w.qskin_dirty_a = 0; w.qskin_dirty_b = w.qskin.len; } // a new table: the skinned runs again
        w.qvertices_dirty_a = 0;
        w.qvertices_dirty_b = w.qvertices.len;
    }
    if (w.indices.len > s.cap_indices || !s.indices) {
        s.cap_indices = grown(s.cap_indices, w.indices.len, 8192);
        if (!make_table(r, s.indices, (u64)s.cap_indices * 4, "3d indices")) return false;
        w.indices_dirty_a = 0;
        w.indices_dirty_b = w.indices.len;
    }
    return true;
}

// A target of the world's. Multisampled, it is kept between passes (the views that share the
// target, the pass split around the depth read), so private rather than memoryless; a pass that
// keeps nothing neither loads nor stores it.
id<MTLTexture> make_image(Renderer* r, MTLPixelFormat format, u32 width, u32 height, u32 samples, const char* name) {
    id<MTLTexture> t = nil;
    @autoreleasepool {
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
        d.storageMode = MTLStorageModePrivate;
        if (samples > 1) {
            d.textureType = MTLTextureType2DMultisample;
            d.sampleCount = samples;
            d.usage       = MTLTextureUsageRenderTarget;
        } else {
            d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        }
        t = [r->device newTextureWithDescriptor:d];
    }
    if (!t) { KV_ERROR("metal", "cannot make the %ux%u %s", width, height, name); return nil; }
    t.label = @(name);
    return t;
}

// The targets for an output of this size and samples: made again when either moved.
bool fit_targets(Renderer* r, R3& s, u32 width, u32 height) {
    bool ms = s.samples > 1;
    if (s.target && s.width == width && s.height == height && (s.ms_target != nil) == ms &&
        (!ms || s.ms_target.sampleCount == s.samples))
        return true;
    rb_defer_release(r, s.target);
    rb_defer_release(r, s.depth);
    rb_defer_release(r, s.ms_target);
    rb_defer_release(r, s.ms_depth);
    s.ms_target = s.ms_depth = nil;
    s.target = make_image(r, kWorldFormat, width, height, 1, "world3 target");
    s.depth  = make_image(r, kDepthFormat, width, height, 1, "world3 depth");
    if (!s.target || !s.depth) return false;
    if (ms) {
        s.ms_target = make_image(r, kWorldFormat, width, height, s.samples, "world3 target (samples)");
        s.ms_depth  = make_image(r, kDepthFormat, width, height, s.samples, "world3 depth (samples)");
        if (!s.ms_target || !s.ms_depth) return false;
    }
    s.width  = width;
    s.height = height;
    KV_INFO("metal", "world3 target %ux%u, %u samples", width, height, s.samples);
    return true;
}

// ---- pipelines ------------------------------------------------------------------------------

// The materials' samplers: mag (nearest, linear) x min (nearest, linear from level 0,
// trilinear and anisotropic) x wrap s x wrap t (repeat, clamp, mirror), in rw3_sampler_of's
// order; their ids in one argument buffer, written once.
bool make_samplers(Renderer* r, R3& s) {
    const MTLSamplerAddressMode wraps[3] = {MTLSamplerAddressModeRepeat, MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeMirrorRepeat};
    s.sampler_set = rb_buffer(r, (usize)kR3Samplers * sizeof(MTLResourceID), MTLResourceStorageModeShared, "3d samplers");
    if (!s.sampler_set) return false;
    MTLResourceID* ids = (MTLResourceID*)s.sampler_set.contents;
    @autoreleasepool {
        MTLSamplerDescriptor* d = [[MTLSamplerDescriptor new] autorelease];
        d.supportArgumentBuffers = YES;
        for (u32 mag = 0; mag < 2; ++mag)
            for (u32 min = 0; min < 3; ++min)
                for (u32 ws = 0; ws < 3; ++ws)
                    for (u32 wt = 0; wt < 3; ++wt) {
                        u32 i = ((mag * 3 + min) * 3 + ws) * 3 + wt;
                        d.magFilter     = mag ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
                        d.minFilter     = min ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
                        d.mipFilter     = min == 2 ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNotMipmapped; // nearest and linear read level 0 alone
                        d.maxAnisotropy = min == 2 && mag ? 8 : 1;
                        d.sAddressMode  = wraps[ws];
                        d.tAddressMode  = wraps[wt];
                        d.rAddressMode  = MTLSamplerAddressModeRepeat;
                        s.samplers[i]   = [r->device newSamplerStateWithDescriptor:d];
                        if (!s.samplers[i]) { KV_ERROR("metal", "cannot make the 3D sampler %u", i); return false; }
                        ids[i] = s.samplers[i].gpuResourceID;
                    }
    }
    return true;
}

bool make_compute(Renderer* r, id<MTLLibrary> lib, const char* entry, id<MTLComputePipelineState>* out) {
    @autoreleasepool {
        id<MTLFunction> fn = [[lib newFunctionWithName:@(entry)] autorelease];
        if (!fn) { KV_ERROR("metal", "the 3D compute library has no %s", entry); return false; }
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

// A render pipeline from a library's two functions. mesh: 0 none (a full-screen triangle, the
// lines, the blended items and decals, which read their own), 1 Vertex3, 2 Vertex3Q, taken at
// kB3Vertices; world: it draws into the world target with its depth and stencil at `samples`;
// the others into the layer's format. Blends: premultiplied (the blended list, the composite),
// by alpha (the debug lines), and the decals' two, which keep the target's alpha: a multiply,
// and premultiplied over. color: whether it writes the color (the depth's clear does not).
enum class Blend3 { None, Premultiplied, Alpha, Multiply, Over };
id<MTLRenderPipelineState> make_graphics(Renderer* r, id<MTLLibrary> lib, const char* vs, const char* fs, u32 mesh, bool world, Blend3 blend,
                                         const char* label, u32 samples = 1, bool color = true) {
    @autoreleasepool {
        id<MTLFunction> v = [[lib newFunctionWithName:@(vs)] autorelease];
        id<MTLFunction> f = [[lib newFunctionWithName:@(fs)] autorelease];
        if (!v || !f) { KV_ERROR("metal", "pipeline %s: the library has no %s or %s", label, vs, fs); return nil; }
        MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor new] autorelease];
        d.label            = @(label);
        d.vertexFunction   = v;
        d.fragmentFunction = f;
        if (mesh) {
            // mesh3's MeshIn and MeshInQ, attribute by attribute (their vk::location).
            MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
            const MTLVertexFormat va[4] = {MTLVertexFormatFloat3, MTLVertexFormatFloat3, MTLVertexFormatFloat2, MTLVertexFormatFloat4};
            const NSUInteger      oa[4] = {0, 12, 24, 32};
            const MTLVertexFormat vq[6] = {MTLVertexFormatUShort4Normalized, MTLVertexFormatShort2Normalized, MTLVertexFormatShort2Normalized,
                                           MTLVertexFormatHalf2,             MTLVertexFormatHalf2,            MTLVertexFormatUChar4Normalized};
            const NSUInteger      oq[6] = {0, 8, 12, 16, 20, 24};
            u32 n = mesh == 2 ? 6 : 4;
            for (u32 i = 0; i < n; ++i) {
                vd.attributes[i].format      = mesh == 2 ? vq[i] : va[i];
                vd.attributes[i].offset      = mesh == 2 ? oq[i] : oa[i];
                vd.attributes[i].bufferIndex = kB3Vertices;
            }
            vd.layouts[kB3Vertices].stride       = mesh == 2 ? sizeof(Vertex3Q) : sizeof(Vertex3);
            vd.layouts[kB3Vertices].stepFunction = MTLVertexStepFunctionPerVertex;
            d.vertexDescriptor = vd;
        }
        if (world) {
            d.colorAttachments[0].pixelFormat = kWorldFormat;
            d.depthAttachmentPixelFormat      = kDepthFormat;
            d.stencilAttachmentPixelFormat    = kDepthFormat;
            d.rasterSampleCount               = samples;
        } else {
            d.colorAttachments[0].pixelFormat = r->layer.pixelFormat;
        }
        MTLRenderPipelineColorAttachmentDescriptor* c = d.colorAttachments[0];
        if (!color) c.writeMask = MTLColorWriteMaskNone;
        if (blend != Blend3::None) {
            c.blendingEnabled             = YES;
            c.rgbBlendOperation           = MTLBlendOperationAdd;
            c.alphaBlendOperation         = MTLBlendOperationAdd;
            c.sourceRGBBlendFactor        = blend == Blend3::Alpha ? MTLBlendFactorSourceAlpha : blend == Blend3::Multiply ? MTLBlendFactorDestinationColor : MTLBlendFactorOne;
            c.destinationRGBBlendFactor   = blend == Blend3::Multiply ? MTLBlendFactorZero : MTLBlendFactorOneMinusSourceAlpha;
            bool keep_alpha = blend == Blend3::Multiply || blend == Blend3::Over;
            c.sourceAlphaBlendFactor      = keep_alpha ? MTLBlendFactorZero : MTLBlendFactorOne;
            c.destinationAlphaBlendFactor = keep_alpha ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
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
        {"gInstances", kB3Instances},   {"gMaterials3", kB3Materials},       {"gMeshes", kB3Meshes},         {"gGroups", kB3Groups},
        {"gDrawOrder", kB3DrawOrder},   {"gCounts", kB3Counts},              {"gStarts", kB3Starts},         {"gRanks", kB3Ranks},
        {"gOrder", kB3Order},           {"gMatrices", kB3Matrices},          {"gIndirect", kB3Indirect},     {"gView", kB3View},
        {"gSamplers3Set", kB3Samplers}, {"gLights", kB3Lights},              {"gInstanceLights", kB3InstanceLights},
        {"gPalette", kB3Palette},       {"gSkin", kB3Skin},                  {"gBlended", kB3Blended},       {"gBlendKeys", kB3BlendKeys},
        {"gBlendOrder", kB3BlendOrder}, {"gBlendDraws", kB3BlendDraws},      {"gIndices3", kB3Indices},      {"gVertices3", kB3Vertices3},
        {"gVertices3Q", kB3Vertices3Q}, {"gBillboards", kB3Billboards},      {"gParticles", kB3Particles},   {"gParticleRuns", kB3ParticleRuns},
        {"gParticleItems", kB3ParticleItems}, {"gBindless", kB3Bindless},    {"gDecals", kB3Decals},         {"gDepth3", kT3Depth},
    };
    static_assert(KV_COUNTOF(tables) == kB3Tables + 3, "every table, the bindless set, the decals and the depth");
    static const MtExpected blend[] = {{"gBlendPush", kB3BlendPush}};
    static const MtExpected clear[] = {{"gClear3", kB3Clear}};
    static const MtExpected composite[] = {{"gPush3", kCompPush}};
    return rb_check_bindings(r, "cull3", tables, kB3Tables) && rb_check_bindings(r, "blend3", tables, kB3Tables) &&
           rb_check_bindings(r, "blend3", blend, 1) && rb_check_bindings(r, "mesh3", tables, KV_COUNTOF(tables)) &&
           rb_check_bindings(r, "sky3", tables, kB3Tables + 1) && rb_check_bindings(r, "sky3", clear, 1) &&
           rb_check_bindings(r, "composite3", composite, KV_COUNTOF(composite));
#else
    (void)r;
    return true;
#endif
}

// The pipelines that draw into the world target, at its samples. Half the meshes' here where
// Vulkan has them all: the sides are the encoder's cull mode, so a two-sided pipeline is its
// one-sided twin again.
bool make_world_pipelines(Renderer* r, R3& s) {
    static const char* const names[kR3Pipelines] = {"mesh3 opaque", "mesh3 opaque two-sided", "mesh3 mask", "mesh3 mask two-sided",
                                                    "mesh3q opaque", "mesh3q opaque two-sided", "mesh3q mask", "mesh3q mask two-sided"};
    for (u32 p = 0; p < kR3Pipelines; ++p) {
        if (p & 1) { s.pipes[p] = [s.pipes[p - 1] retain]; continue; }
        bool q = p >= 4;
        s.pipes[p] = make_graphics(r, s.mesh_lib, q ? "vs_mesh_q" : "vs_mesh", (p & 2) ? "fs_mask" : "fs_opaque", q ? 2 : 1, true, Blend3::None,
                                   names[p], s.samples);
        if (!s.pipes[p]) return false;
    }
    s.sky         = make_graphics(r, s.sky_lib, "vs_sky", "fs_sky", 0, true, Blend3::None, "sky3", s.samples);
    s.clear_color = make_graphics(r, s.sky_lib, "vs_sky", "fs_clear", 0, true, Blend3::None, "world3 clear", s.samples);
    s.clear_depth = make_graphics(r, s.sky_lib, "vs_sky", "fs_clear", 0, true, Blend3::None, "world3 clear depth", s.samples, false);
    s.blend       = make_graphics(r, s.mesh_lib, "vs_blend", "fs_blend", 0, true, Blend3::Premultiplied, "mesh3 blend", s.samples);
    s.decal_mul   = make_graphics(r, s.mesh_lib, "vs_decal", "fs_decal", 0, true, Blend3::Multiply, "decal3 multiply", s.samples);
    s.decal_alpha = make_graphics(r, s.mesh_lib, "vs_decal", "fs_decal", 0, true, Blend3::Over, "decal3 alpha", s.samples);
    return s.sky && s.clear_color && s.clear_depth && s.blend && s.decal_mul && s.decal_alpha;
}

void drop_world_pipelines(Renderer* r, R3& s) {
    id<MTLRenderPipelineState>* ps[] = {&s.sky, &s.clear_color, &s.clear_depth, &s.blend, &s.decal_mul, &s.decal_alpha};
    for (id<MTLRenderPipelineState>& p : s.pipes) { rb_defer_release(r, p); p = nil; }
    for (id<MTLRenderPipelineState>* p : ps) { rb_defer_release(r, *p); *p = nil; }
}

// The depth and stencil states: the stencil's bit 0 is what takes no decals.
bool make_depth_states(Renderer* r, R3& s) {
    @autoreleasepool {
        MTLStencilDescriptor* write = [[MTLStencilDescriptor new] autorelease]; // the reference (0 or 1) into bit 0
        write.stencilCompareFunction    = MTLCompareFunctionAlways;
        write.depthStencilPassOperation = MTLStencilOperationReplace;
        write.readMask                  = 1;
        write.writeMask                 = 1;
        MTLStencilDescriptor* decal = [[MTLStencilDescriptor new] autorelease]; // where bit 0 is 0 (the reference)
        decal.stencilCompareFunction = MTLCompareFunctionEqual;
        decal.readMask               = 1;
        decal.writeMask              = 0;
        MTLStencilDescriptor* clear = [[MTLStencilDescriptor new] autorelease]; // all of it to 0 (the reference)
        clear.stencilCompareFunction    = MTLCompareFunctionAlways;
        clear.depthStencilPassOperation = MTLStencilOperationReplace;
        MTLDepthStencilDescriptor* d = [[MTLDepthStencilDescriptor new] autorelease];
        d.depthCompareFunction = MTLCompareFunctionGreater; // reverse-Z: nearer is greater
        d.depthWriteEnabled    = YES;
        d.frontFaceStencil = d.backFaceStencil = write;
        d.label                = @"world3 depth";
        s.depth_state = [r->device newDepthStencilStateWithDescriptor:d];
        d.frontFaceStencil = d.backFaceStencil = nil;
        d.depthWriteEnabled    = NO;
        d.label                = @"mesh3 blend depth";
        s.blend_depth = [r->device newDepthStencilStateWithDescriptor:d];
        d.depthCompareFunction = MTLCompareFunctionEqual; // the sky: only where the clear (far) still is
        d.label                = @"sky3 depth";
        s.sky_depth = [r->device newDepthStencilStateWithDescriptor:d];
        d.depthCompareFunction = MTLCompareFunctionAlways; // a decal's box: its back faces, wherever they are
        d.frontFaceStencil = d.backFaceStencil = decal;
        d.label                = @"decal3 depth";
        s.decal_depth = [r->device newDepthStencilStateWithDescriptor:d];
        d.depthWriteEnabled    = YES; // the rectangle's clear: the far plane, written
        d.frontFaceStencil = d.backFaceStencil = clear;
        d.label                = @"world3 clear depth";
        s.clear_state = [r->device newDepthStencilStateWithDescriptor:d];
    }
    return s.depth_state && s.blend_depth && s.sky_depth && s.decal_depth && s.clear_state;
}

bool make_pipelines(Renderer* r, R3& s) {
    if (!rb_load_library(r, "cull3", &s.cull_lib) || !rb_load_library(r, "blend3", &s.blend_lib) || !rb_load_library(r, "mesh3", &s.mesh_lib) ||
        !rb_load_library(r, "sky3", &s.sky_lib) || !rb_load_library(r, "composite3", &s.composite_lib) || !check_bindings(r))
        return false;
    if (!make_compute(r, s.cull_lib, "cs_cull", &s.cs_cull) || !make_compute(r, s.cull_lib, "cs_scan", &s.cs_scan) ||
        !make_compute(r, s.cull_lib, "cs_scatter", &s.cs_scatter) || !make_compute(r, s.blend_lib, "cs_blend_keys", &s.cs_blend_keys) ||
        !make_compute(r, s.blend_lib, "cs_blend_sort", &s.cs_blend_sort) || !make_compute(r, s.blend_lib, "cs_blend_draws", &s.cs_blend_draws))
        return false;
    s.composite = make_graphics(r, s.composite_lib, "vs_composite", "fs_composite", 0, false, Blend3::Premultiplied, "composite3");
    return s.composite && make_samplers(r, s) && make_world_pipelines(r, s) && make_depth_states(r, s);
}

// The samples a view asks for, as the device has them for the target and its depth: the most
// it takes at or below.
u32 samples_for(Renderer* r, u32 asked) {
    u32 n = asked >= 8 ? 8 : asked >= 4 ? 4 : asked >= 2 ? 2 : 1;
    while (n > 1 && ![r->device supportsTextureSampleCount:n]) n /= 2;
    return n;
}

// The world pipelines and targets at the view's samples: made again when they move.
bool fit_samples(Renderer* r, R3& s, u32 asked) {
    u32 n = samples_for(r, asked);
    if (n == s.samples) return true;
    drop_world_pipelines(r, s);
    s.samples = n;
    return make_world_pipelines(r, s);
}

bool make_ready(Renderer* r, R3& s) {
    if (s.ready || s.failed) return s.ready;
    s.failed = true;
    if (!make_pipelines(r, s)) { KV_ERROR("metal", "the 3D path could not be made: no 3D view is drawn"); return false; }
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        if (!(s.palettes[i] = rb_buffer(r, (usize)kR3MaxPalette * 48, MTLResourceStorageModeShared, "3d palette"))) return false;
        for (u32 v = 0; v < kR3MaxViews; ++v)
            if (!(s.views[i][v] = rb_buffer(r, sizeof(GpuView3), MTLResourceStorageModeShared, "3d view")) ||
                !(s.lights[i][v] = rb_buffer(r, (usize)kR3MaxLights * sizeof(GpuLight3), MTLResourceStorageModeShared, "3d lights")))
                return false;
    }
    if (!(s.blank_depth = make_image(r, MTLPixelFormatDepth32Float, 1, 1, 1, "world3 blank depth"))) return false;
    s.failed = false;
    s.ready = true;
    return true;
}

// Nothing in flight.
void destroy_now(R3& s) {
    id* objs[] = {&s.instances, &s.materials, &s.meshes, &s.groups, &s.draw_order, &s.counts, &s.starts, &s.ranks, &s.order,
                  &s.matrices, &s.indirect, &s.vertices, &s.indices, &s.qvertices, &s.instance_lights, &s.qskin, &s.billboards,
                  &s.blended, &s.blend_keys, &s.blend_order, &s.blend_draws, &s.sampler_set,
                  &s.cull_lib, &s.blend_lib, &s.mesh_lib, &s.sky_lib, &s.composite_lib, &s.cs_cull, &s.cs_scan, &s.cs_scatter,
                  &s.cs_blend_keys, &s.cs_blend_sort, &s.cs_blend_draws, &s.depth_state, &s.sky_depth, &s.blend_depth,
                  &s.decal_depth, &s.clear_state, &s.sky, &s.blend, &s.decal_mul, &s.decal_alpha, &s.clear_color, &s.clear_depth,
                  &s.composite, &s.target, &s.depth, &s.ms_target, &s.ms_depth, &s.blank_depth};
    for (id* o : objs) drop(*o);
    for (auto& per : s.views) for (id<MTLBuffer>& b : per) drop(b);
    for (auto& per : s.lights) for (id<MTLBuffer>& b : per) drop(b);
    for (id<MTLBuffer>& b : s.palettes) drop(b);
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        drop(s.particles[i]);
        drop(s.particle_runs[i]);
        drop(s.particle_items[i]);
        drop(s.decals[i]);
    }
    for (id<MTLSamplerState>& x : s.samplers) drop(x);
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

// A material's maps' texture slots (0 where it has none, or the texture has no pixels yet). A
// color map's texture that is not sRGB is logged once by name (a few).
void material_slots(Renderer* r, R3& s, const Material3Desc& m, u32 out[kR3Maps]) {
    Handle maps[kR3Maps];
    rw3_material_maps(m, maps);
    for (u32 i = 0; i < kR3Maps; ++i) {
        out[i] = maps[i].is_null() ? 0 : renderer_texture_slot(r, maps[i]);
        u32 slot = out[i];
        bool color = i == 0 || i == 4;
        if (color && slot && r->textures.is_alive(slot) && r->textures.items[slot].format == TextureFormat::RGBA8_UNORM && s.warned_unorm < 8) {
            ++s.warned_unorm;
            KV_WARN("metal", "texture '%s' is in a color slot but RGBA8_UNORM: read as it is, not decoded from sRGB", name_str(r->textures.items[slot].name));
        }
    }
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
        // The billboards' rows beside them, the same run (zero for what is not one), once the
        // world has any.
        if (w.has_billboards)
            stage(s.billboards, (u64)a * sizeof(GpuBillboard3), (u64)(b - a) * sizeof(GpuBillboard3),
                  [&](void* p) { rw3_stage_billboards(w, a, b, (GpuBillboard3*)p); });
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
                u32 slots[kR3Maps] = {};
                if (w.materials.is_alive(i)) material_slots(r, s, w.materials.items[i].desc, slots);
                rw3_material_row(w, i, slots, dst[i - a]);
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
    if (s.blended_uploaded != w.blended_version) { // the blended list, when one joined or left
        ok &= copy_in(r, f, s.blended, 0, w.blended.data, (u64)w.blended.len * 4);
        s.blended_uploaded = w.blended_version;
    }
    if (w.vertices_dirty_a != w.vertices_dirty_b) {
        ok &= copy_in(r, f, s.vertices, (u64)w.vertices_dirty_a * sizeof(Vertex3), &w.vertices[w.vertices_dirty_a],
                      (u64)(w.vertices_dirty_b - w.vertices_dirty_a) * sizeof(Vertex3));
        w.vertices_dirty_a = w.vertices_dirty_b = 0;
    }
    if (w.qvertices_dirty_a != w.qvertices_dirty_b) {
        ok &= copy_in(r, f, s.qvertices, (u64)w.qvertices_dirty_a * sizeof(Vertex3Q), &w.qvertices[w.qvertices_dirty_a],
                      (u64)(w.qvertices_dirty_b - w.qvertices_dirty_a) * sizeof(Vertex3Q));
        w.qvertices_dirty_a = w.qvertices_dirty_b = 0;
    }
    if (w.qskin_dirty_a != w.qskin_dirty_b) { // skinned meshes' runs only (3D slice 4)
        ok &= copy_in(r, f, s.qskin, (u64)w.qskin_dirty_a * sizeof(SkinVertex3), &w.qskin[w.qskin_dirty_a],
                      (u64)(w.qskin_dirty_b - w.qskin_dirty_a) * sizeof(SkinVertex3));
        w.qskin_dirty_a = w.qskin_dirty_b = 0;
    }
    if (w.indices_dirty_a != w.indices_dirty_b) {
        ok &= copy_in(r, f, s.indices, (u64)w.indices_dirty_a * 4, &w.indices[w.indices_dirty_a], (u64)(w.indices_dirty_b - w.indices_dirty_a) * 4);
        w.indices_dirty_a = w.indices_dirty_b = 0;
    }
    if (!ok) KV_ERROR("metal", "the frame ring could not hold the 3D uploads: some rows are a frame late");
}

// A shared table of this frame's, grown (by doubling, from `least` rows) to hold `n` rows of
// `row` bytes. False when it could not be made.
bool fit_host(Renderer* r, id<MTLBuffer>& b, u32& cap, u32 n, u32 row, u32 least, const char* name) {
    if (b && n <= cap) return true;
    u32 c = grown(cap, n ? n : 1, least);
    rb_defer_release(r, b);
    b = rb_buffer(r, (usize)c * row, MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined, name);
    if (!b) { cap = 0; return false; }
    cap = c;
    return true;
}

// The frame's particles, runs and items into this frame's tables (3D slice 5). False when a
// table could not be made: then no particle is drawn.
bool write_particles(Renderer* r, R3& s, u32 fi) {
    RenderWorld3& w = s.world;
    if (!fit_host(r, s.particles[fi], s.cap_particles[fi], w.particles.len, sizeof(Particle3), 1024, "3d particles") ||
        !fit_host(r, s.particle_runs[fi], s.cap_runs[fi], w.particle_runs.len, sizeof(GpuParticleRun3), 64, "3d particle runs") ||
        !fit_host(r, s.particle_items[fi], s.cap_items[fi], w.particle_items.len, 4, 1024, "3d particle items"))
        return false;
    memcpy(s.particles[fi].contents, w.particles.data, (usize)w.particles.len * sizeof(Particle3));
    memcpy(s.particle_runs[fi].contents, w.particle_runs.data, (usize)w.particle_runs.len * sizeof(GpuParticleRun3));
    memcpy(s.particle_items[fi].contents, w.particle_items.data, (usize)w.particle_items.len * 4);
    return true;
}

// The frame's decals into this frame's table (3D slice 5). False when it could not be made:
// then no decal is drawn.
bool write_decals(Renderer* r, R3& s, u32 fi) {
    RenderWorld3& w = s.world;
    if (!fit_host(r, s.decals[fi], s.cap_decals[fi], w.decals.len, sizeof(GpuDecal3), 64, "3d decals")) return false;
    memcpy(s.decals[fi].contents, w.decals.data, (usize)w.decals.len * sizeof(GpuDecal3));
    return true;
}

// Every table at its index, view `vi`'s among them, then the frame's bindless set: kB3Tables + 1 of them.
void tables_of(R3& s, FrameInFlight& f, u32 fi, u32 vi, id<MTLBuffer> out[kB3Tables + 1]) {
    id<MTLBuffer> bound[kB3Tables + 1] = {
        s.instances,  s.materials,   s.meshes,        s.groups,          s.draw_order,      s.counts,          s.starts,
        s.ranks,      s.order,       s.matrices,      s.indirect,        s.views[fi][vi],   s.sampler_set,     s.lights[fi][vi],
        s.instance_lights, s.palettes[fi], s.qskin,   s.blended,         s.blend_keys,      s.blend_order,     s.blend_draws,
        s.indices,    s.vertices,    s.qvertices,     s.billboards,      s.particles[fi],   s.particle_runs[fi], s.particle_items[fi],
        f.bindless};
    static_assert(kB3View == 11 && kB3Samplers == 12 && kB3Skin == 16 && kB3Indices == 21 && kB3ParticleItems == 27 && kB3Bindless == kB3Tables,
                  "the tables in binding order");
    for (u32 i = 0; i <= kB3Tables; ++i) out[i] = bound[i];
}

// View `vi`'s cull: its view block and light table written, its counts cleared, then cull,
// scan and scatter, and the blended list's keys, sort and draws, in one serial encoder.
void compute(Renderer* r, R3& s, FrameInFlight& f, const RenderView& view, u32 vi) {
    RenderWorld3& w = s.world;
    const View3& v = w.views[vi];
    u32 fi = (u32)(&f - r->frames);
    u32 lights = rw3_light_table(w, v, view.alpha, (GpuLight3*)s.lights[fi][vi].contents, kR3MaxLights);
    const ViewPixels3& px = s.rects[vi];
    GpuView3 block;
    rw3_view_block(w, v, (f32)(px.x1 - px.x0) / (f32)(px.y1 - px.y0), view.alpha, lights, block);
    // Metal's clip space has y up: the projection's y row the other way, and with it the second
    // column of the inverse.
    for (u32 c = 0; c < 4; ++c) {
        block.view_proj[c * 4 + 1] = -block.view_proj[c * 4 + 1];
        block.inv_view_proj[4 + c] = -block.inv_view_proj[4 + c];
    }
    block.forward[3] = (f32)s.samples;
    block.view_index = vi;
    // The particle runs' lights for this view (3D slice 5), into this frame's run table.
    if (w.particle_runs.len) rw3_particle_lights(w, vi, (const GpuLight3*)s.lights[fi][vi].contents, lights, (GpuParticleRun3*)s.particle_runs[fi].contents);
    if (v.env.sky == Sky3::Cubemap)
        for (u32 k = 0; k < 6; ++k) block.sky_slots[k] = v.env.sky_faces[k].is_null() ? 0 : renderer_texture_slot(r, v.env.sky_faces[k]);
    memcpy(s.views[fi][vi].contents, &block, sizeof block);

    // The groups' visible counts start at zero for this view's cull (after the view before's
    // draws, which read what the cull writes: Metal orders them).
    id<MTLBlitCommandEncoder> clear = [f.rec blitCommandEncoder];
    clear.label = @"cull3 counts";
    [clear fillBuffer:s.counts range:NSMakeRange(0, (NSUInteger)s.cap_groups * 4) value:0];
    [clear endEncoding];

    MTLComputePassDescriptor* cp = [MTLComputePassDescriptor computePassDescriptor];
    cp.dispatchType = MTLDispatchTypeSerial; // in order, each dispatch's writes seen by the next
    id<MTLComputeCommandEncoder> enc = [f.rec computeCommandEncoderWithDescriptor:cp];
    enc.label = @"cull3";
    id<MTLBuffer> bound[kB3Tables + 1];
    tables_of(s, f, fi, vi, bound);
    NSUInteger offsets[kB3Tables] = {};
    [enc setBuffers:bound offsets:offsets withRange:NSMakeRange(0, kB3Tables)];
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
    // The blended list (3D slice 5): keys from where the cull placed each row, a bitonic sort of
    // the pairs over the list padded to a power of two, then the draws in the sorted order.
    if (u32 nb = rw3_blend_items(w)) {
        u32 size = 1;
        while (size < nb) size *= 2;
        struct { u32 count, size, j, k, instances, pad[3]; } push{nb, size, 0, 0, w.blended.len < nb ? w.blended.len : nb, {}};
        MTLSize groups = MTLSizeMake((size + kR3Group - 1) / kR3Group, 1, 1);
        [enc pushDebugGroup:@"blend3"];
        [enc setComputePipelineState:s.cs_blend_keys];
        [enc setBytes:&push length:sizeof push atIndex:kB3BlendPush];
        [enc dispatchThreadgroups:groups threadsPerThreadgroup:group];
        [enc setComputePipelineState:s.cs_blend_sort];
        for (push.k = 2; push.k <= size; push.k *= 2)
            for (push.j = push.k / 2; push.j > 0; push.j /= 2) {
                [enc setBytes:&push length:sizeof push atIndex:kB3BlendPush];
                [enc dispatchThreadgroups:groups threadsPerThreadgroup:group];
            }
        [enc setComputePipelineState:s.cs_blend_draws];
        [enc setBytes:&push length:sizeof push atIndex:kB3BlendPush];
        [enc dispatchThreadgroups:MTLSizeMake((nb + kR3Group - 1) / kR3Group, 1, 1) threadsPerThreadgroup:group];
        [enc popDebugGroup];
    }
    [enc endEncoding];
}

// Whether the views share the target: more than one, or one short of the whole of it. Then
// world_begin clears the whole target once and each view loads it, where one view over all of
// it clears as its pass begins.
bool shared_target(const R3& s) {
    const RenderWorld3& w = s.world;
    if (w.view_count != 1) return true;
    const ViewPixels3& p = s.rects[0];
    return p.x0 || p.y0 || p.x1 != s.width || p.y1 != s.height;
}

// Several views: the target cleared whole, to nothing and the far plane, by a pass with no draws.
void world_begin(R3& s, FrameInFlight& f) {
    if (!shared_target(s)) return;
    bool ms = s.samples > 1;
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture     = ms ? s.ms_target : s.target;
    rp.colorAttachments[0].loadAction  = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor  = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
    rp.depthAttachment.texture         = ms ? s.ms_depth : s.depth;
    rp.depthAttachment.loadAction      = MTLLoadActionClear;
    rp.depthAttachment.storeAction     = MTLStoreActionStore;
    rp.depthAttachment.clearDepth      = 0.0; // reverse-Z: far
    rp.stencilAttachment.texture       = rp.depthAttachment.texture;
    rp.stencilAttachment.loadAction    = MTLLoadActionClear;
    rp.stencilAttachment.storeAction   = MTLStoreActionStore;
    rp.stencilAttachment.clearStencil  = 0;
    id<MTLRenderCommandEncoder> enc = [f.rec renderCommandEncoderWithDescriptor:rp];
    enc.label = @"world3 clear";
    [enc endEncoding];
}

// Binds every table, view `vi`'s, to both stages of an open world pass; the decals at theirs,
// the opaque's depth (or the blank) at texture 0.
void bind_tables(Renderer* r, R3& s, FrameInFlight& f, u32 vi, id<MTLRenderCommandEncoder> enc) {
    u32 fi = (u32)(&f - r->frames);
    id<MTLBuffer> bound[kB3Tables + 2];
    tables_of(s, f, fi, vi, bound);
    bound[kB3Decals] = s.decals[fi];
    NSUInteger offsets[kB3Tables + 2] = {};
    [enc setVertexBuffers:bound offsets:offsets withRange:NSMakeRange(0, kB3Tables + 2)];
    [enc setFragmentBuffers:bound offsets:offsets withRange:NSMakeRange(0, kB3Tables + 2)];
    [enc setFragmentTexture:s.depth_read ? s.depth : s.blank_depth atIndex:kT3Depth];
    rb_use_textures(r, enc);
}

// View `vi`'s groups, an indexed indirect draw each: a pipeline's groups that take decals
// first, writing 0 into the stencil, then those that take none, writing 1 (3D slice 5).
void draw_groups(R3& s, u32 vi, id<MTLRenderCommandEncoder> enc) {
    (void)vi;
    RenderWorld3& w = s.world;
    u32 draws = 0;
    if (w.draw_order.len) {
        [enc setDepthStencilState:s.depth_state];
        // The triangles are counter-clockwise seen from the front (types3.h), and with y up
        // in clip space they stay so in Metal's window.
        [enc setFrontFacingWinding:MTLWindingCounterClockwise];
        u32 format_bound = 99;
        for (u32 p = 0; p < kR3Pipelines; ++p) {
            if (!w.pipeline_count[p]) continue;
            u32 format = p >= 4 ? 1 : 0;
            if (format != format_bound) {
                [enc setVertexBuffer:format ? s.qvertices : s.vertices offset:0 atIndex:kB3Vertices];
                format_bound = format;
            }
            [enc setRenderPipelineState:s.pipes[p]];
            [enc setCullMode:(p & 1) ? MTLCullModeNone : MTLCullModeBack];
            u32 first = w.pipeline_first[p], n = w.pipeline_count[p], takes = w.pipeline_decals[p];
            for (u32 k = first; k < first + n; ++k, ++draws) {
                if (k == first) [enc setStencilReferenceValue:takes ? 0 : 1];
                else if (k == first + takes) [enc setStencilReferenceValue:1];
                [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt32 indexBuffer:s.indices indexBufferOffset:0
                            indirectBuffer:s.indirect indirectBufferOffset:(NSUInteger)k * kDrawStride];
            }
        }
    }
    KV_COUNTER("3d indirect draws", draws);
}

// View `vi`'s decals over the opaque (3D slice 5), multiplied first, then over: a box each, its
// back faces, where the stencil says the surface takes them; then its sky where nothing was
// drawn; then its blended list, far to near: a draw a slot, none for a slot culled in this view.
void draw_rest(R3& s, u32 vi, id<MTLRenderCommandEncoder> enc) {
    RenderWorld3& w = s.world;
    const View3& v = w.views[vi];
    [enc setFrontFacingWinding:MTLWindingCounterClockwise];
    if (u32 nd = w.decals.len) {
        u32 mul = w.decals_multiply;
        [enc setDepthStencilState:s.decal_depth];
        [enc setStencilReferenceValue:0];
        [enc setCullMode:MTLCullModeFront];
        if (mul) {
            [enc setRenderPipelineState:s.decal_mul];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:36 instanceCount:mul baseInstance:0];
        }
        if (nd > mul) {
            [enc setRenderPipelineState:s.decal_alpha];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:36 instanceCount:nd - mul baseInstance:mul];
        }
        KV_COUNTER("3d decals", nd);
    }
    [enc setCullMode:MTLCullModeNone];
    if (v.env.sky != Sky3::None) {
        [enc setRenderPipelineState:s.sky];
        [enc setDepthStencilState:s.sky_depth];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    if (u32 nb = rw3_blend_items(w)) {
        [enc setRenderPipelineState:s.blend];
        [enc setDepthStencilState:s.blend_depth];
        for (u32 k = 0; k < nb; ++k)
            [enc drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:s.blend_draws indirectBufferOffset:(NSUInteger)k * kBlendStride];
    }
}

// A render pass over the world target's attachments (the samples under MSAA), with these load
// and store actions; the color's and the depth's resolves where a store action asks for one.
id<MTLRenderCommandEncoder> begin_pass(R3& s, FrameInFlight& f, MTLLoadAction load, MTLClearColor clear, MTLStoreAction color_store,
                                       MTLStoreAction depth_store, MTLStoreAction stencil_store, NSString* label) {
    bool ms = s.samples > 1;
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture     = ms ? s.ms_target : s.target;
    rp.colorAttachments[0].loadAction  = load;
    rp.colorAttachments[0].storeAction = color_store;
    rp.colorAttachments[0].clearColor  = clear;
    rp.depthAttachment.texture         = ms ? s.ms_depth : s.depth;
    rp.depthAttachment.loadAction      = load;
    rp.depthAttachment.storeAction     = depth_store;
    rp.depthAttachment.clearDepth      = 0.0; // reverse-Z: far
    rp.stencilAttachment.texture       = rp.depthAttachment.texture;
    rp.stencilAttachment.loadAction    = load;
    rp.stencilAttachment.storeAction   = stencil_store;
    rp.stencilAttachment.clearStencil  = 0;
    auto resolves = [](MTLStoreAction a) { return a == MTLStoreActionMultisampleResolve || a == MTLStoreActionStoreAndMultisampleResolve; };
    if (ms && resolves(color_store)) rp.colorAttachments[0].resolveTexture = s.target;
    if (ms && resolves(depth_store)) {
        rp.depthAttachment.resolveTexture     = s.depth;
        rp.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterMax;
    }
    id<MTLRenderCommandEncoder> enc = [f.rec renderCommandEncoderWithDescriptor:rp];
    enc.label = label;
    return enc;
}

// View `vi`'s pass over its rectangle: cleared to its clear (or, over the view before, its
// color kept), its groups drawn, its decals, its sky, its blended list. Split around a read of
// the depth (3D slice 5) when this frame has a reader: the first pass draws the groups and
// stores what the second loads, resolving the depth under MSAA; the second samples the depth
// (its resolve under MSAA, else the attachment it tests and does not write).
void world_view(Renderer* r, R3& s, FrameInFlight& f, u32 vi) {
    RenderWorld3& w = s.world;
    const View3& v = w.views[vi];
    const ViewPixels3& px = s.rects[vi];
    bool ms = s.samples > 1;
    bool split = s.depth_read;
    bool keep = v.over_previous; // this view keeps the color under it
    bool shared = shared_target(s);
    // The store actions. One view over all of the target keeps only what the composite, the
    // depth's readers and debug3 read; views that share it keep everything, samples too, since
    // a later pass's resolve writes the whole target.
    MTLStoreAction keep_ms = ms ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionStore; // stored and resolved
    MTLStoreAction end_ms  = ms ? MTLStoreActionMultisampleResolve : MTLStoreActionStore;         // resolved
    MTLStoreAction color_end = shared ? keep_ms : end_ms;
    MTLStoreAction depth_end = shared ? keep_ms : end_ms;
    MTLStoreAction stencil_end = shared ? MTLStoreActionStore : MTLStoreActionDontCare;
    MTLClearColor clear = v.clear ? MTLClearColorMake(v.clear_color.r, v.clear_color.g, v.clear_color.b, v.clear_color.a) : MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
    MTLLoadAction load = shared ? MTLLoadActionLoad : MTLLoadActionClear;
    MTLViewport vp{(double)px.x0, (double)px.y0, (double)(px.x1 - px.x0), (double)(px.y1 - px.y0), 0.0, 1.0};
    MTLScissorRect area{px.x0, px.y0, px.x1 - px.x0, px.y1 - px.y0};
    id<MTLRenderCommandEncoder> enc =
        split ? begin_pass(s, f, load, clear, MTLStoreActionStore, keep_ms, MTLStoreActionStore, @"world3")
              : begin_pass(s, f, load, clear, color_end, depth_end, stencil_end, @"world3");
    [enc setViewport:vp];
    [enc setScissorRect:area];
    // A shared target's rectangle: its own clear drawn, or under a view over the one before,
    // the depth and stencil cleared (each at the far plane and 0).
    if (shared && (keep || v.clear)) {
        const f32 fill[4] = {(f32)clear.red, (f32)clear.green, (f32)clear.blue, (f32)clear.alpha};
        [enc setRenderPipelineState:keep ? s.clear_depth : s.clear_color];
        [enc setDepthStencilState:s.clear_state];
        [enc setStencilReferenceValue:0];
        [enc setCullMode:MTLCullModeNone];
        [enc setFragmentBytes:fill length:sizeof fill atIndex:kB3Clear];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    bind_tables(r, s, f, vi, enc);
    if (!split) {
        draw_groups(s, vi, enc);
        draw_rest(s, vi, enc);
        [enc endEncoding];
        return;
    }
    // The depth is read in the second pass: unbound here, so this pass writes it freely.
    [enc setFragmentTexture:s.blank_depth atIndex:kT3Depth];
    draw_groups(s, vi, enc);
    [enc endEncoding];
    enc = begin_pass(s, f, MTLLoadActionLoad, clear, color_end, shared ? MTLStoreActionStore : MTLStoreActionDontCare, stencil_end,
                     @"world3 after the depth");
    // Resolved by the first pass, and being read: neither written nor resolved here.
    [enc setViewport:vp];
    [enc setScissorRect:area];
    bind_tables(r, s, f, vi, enc);
    draw_rest(s, vi, enc);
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
    s.debug_pipe = make_graphics(r, s.debug_lib, "vs_debug", "fs_debug", 0, false, Blend3::Alpha, "debug3");
    s.debug_failed = s.debug_pipe == nil;
    return s.debug_pipe != nil;
}

// The lines debug3 handed over, in view `vi`'s rectangle after its composite, in the same
// pass, tested against its depth. The caller forgets them after the last view.
void debug_lines(Renderer* r, R3& s, FrameInFlight& f, u32 vi, bool* uploaded) {
    Array<DebugLine3>& lines = s.world.debug_lines;
    if (!lines.len) return;
    u32 fi = (u32)(&f - r->frames);
    usize bytes = (usize)lines.len * sizeof(DebugLine3);
    if (!fit_debug(r, s)) return;
    id<MTLBuffer>& lb = s.debug_lines[fi];
    if (!*uploaded) {
        if (!lb || lb.length < bytes) {
            rb_defer_release(r, lb);
            lb = rb_buffer(r, bytes < 64 * 1024 ? 64 * 1024 : bytes * 2, MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined, "debug3 lines");
            if (!lb) return;
        }
        memcpy(lb.contents, lines.data, bytes);
        *uploaded = true;
    }
    const ViewPixels3& px = s.rects[vi];
    // The quad's size in pixels is the view's rectangle's; the depth is the target's, which is
    // the output's size here.
    struct { f32 w, h, scale, pad; } push{(f32)(px.x1 - px.x0), (f32)(px.y1 - px.y0), (f32)s.width / (f32)(f.width ? f.width : 1), 0.0f};
    id<MTLRenderCommandEncoder> enc = f.enc;
    [enc pushDebugGroup:@"debug3"];
    [enc setViewport:(MTLViewport){(double)px.x0, (double)px.y0, (double)(px.x1 - px.x0), (double)(px.y1 - px.y0), 0.0, 1.0}];
    [enc setScissorRect:(MTLScissorRect){px.x0, px.y0, px.x1 - px.x0, px.y1 - px.y0}];
    [enc setRenderPipelineState:s.debug_pipe];
    [enc setVertexBuffer:lb offset:0 atIndex:kDebugLines];
    [enc setVertexBuffer:s.views[fi][vi] offset:0 atIndex:kDebugView];
    [enc setVertexBytes:&push length:sizeof push atIndex:kDebugPush];
    [enc setFragmentBytes:&push length:sizeof push atIndex:kDebugPush];
    [enc setFragmentTexture:s.depth atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:lines.len];
    [enc popDebugGroup];
}
#endif

// View `vi`'s rectangle of the world target, exposed and tonemapped, over what is below it, in
// the open pass (the window's, or the post pass's world target, the same size).
void composite(R3& s, FrameInFlight& f, u32 vi) {
    const View3& v = s.world.views[vi];
    const ViewPixels3& px = s.rects[vi];
    struct { f32 exposure; u32 tonemap; f32 scale; u32 pad; } push{v.exposure, (u32)v.tonemap, 1.0f, 0};
    id<MTLRenderCommandEncoder> enc = f.enc;
    [enc pushDebugGroup:@"composite3"];
    [enc setViewport:(MTLViewport){0.0, 0.0, (double)f.width, (double)f.height, 0.0, 1.0}];
    [enc setScissorRect:(MTLScissorRect){px.x0, px.y0, px.x1 - px.x0, px.y1 - px.y0}];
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
        // The world target's samples are the first view's: one target serves them all.
        if (!fit_samples(r, *s, s->world.views[0].samples) || !fit_targets(r, *s, f->width, f->height)) return false;
        bool any = false;
        for (u32 v = 0; v < s->world.view_count; ++v) {
            s->rects[v] = view3_pixels(s->world.views[v], f->width, f->height);
            any |= s->rects[v].x1 > s->rects[v].x0 && s->rects[v].y1 > s->rects[v].y0;
        }
        if (!any || !rw3_first_layer(s->world, layer)) return false;
        s->drawing = true;
        return true;
    }
    case Rc3Point::Uploads:
        if (s->ready) uploads(r, *s, *f);
        return false;
    case Rc3Point::Compute:
        return false; // each view's cull is in World, before its pass: the views share the cull's tables
    case Rc3Point::World: {
        if (!s->drawing) return false;
        u32 fi = (u32)(f - r->frames);
        if (!write_particles(r, *s, fi)) { s->world.particles.clear(); s->world.particle_runs.clear(); s->world.particle_items.clear(); s->world.soft_runs = 0; }
        if (!write_decals(r, *s, fi)) { s->world.decals.clear(); s->world.decals_multiply = 0; }
        s->depth_read = rw3_reads_depth(s->world); // soft particles or decals read the opaque's depth: each view's pass is split around it
        rw3_palette_rows(s->world, (f32*)s->palettes[fi].contents, kR3MaxPalette); // the frame's poses, every view's
        world_begin(*s, *f);
        for (u32 v = 0; v < s->world.view_count; ++v) {
            const ViewPixels3& px = s->rects[v];
            if (px.x1 <= px.x0 || px.y1 <= px.y0) continue;
            compute(r, *s, *f, view, v);
            world_view(r, *s, *f, v);
        }
        return false;
    }
    case Rc3Point::Composite: {
        if (!s->drawing) return false;
        i32 here = *layer;
#if KV_DEV
        bool uploaded = false;
#endif
        // The views at this layer; one over another is in its rectangle already.
        for (u32 v = 0; v < s->world.view_count; ++v) {
            const View3& vw = s->world.views[v];
            const ViewPixels3& px = s->rects[v];
            if (vw.layer != here || vw.over_previous || px.x1 <= px.x0 || px.y1 <= px.y0) continue;
            composite(*s, *f, v);
#if KV_DEV
            debug_lines(r, *s, *f, v, &uploaded);
#endif
        }
        // The sprites set no scissor of their own: the whole output again.
        [f->enc setScissorRect:(MTLScissorRect){0, 0, f->width, f->height}];
        [f->enc setViewport:(MTLViewport){0.0, 0.0, (double)f->width, (double)f->height, 0.0, 1.0}];
        if (!rw3_next_layer(s->world, here, layer)) {
#if KV_DEV
            s->world.debug_lines.clear(); // drawn in every view: forgotten after the last
#endif
        }
        return false;
    }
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
    g_r3->world.blend_supported = true; // 3D slice 5: sorted blending
    return &g_r3->world;
}

} } // namespace kv::rb_mt
