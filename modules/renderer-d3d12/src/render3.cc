// The D3D12 backend's 3D half (render3; docs/design/render3-seam.md). Compiled alone, out of
// the backend's unity file: nothing in the backend refers to it, so a program that does not
// link render3, which calls r3_install and r3_world, links none of it. renderer-vulkan's
// render3.cc, with barriers as state transitions and bindings as root parameters.
//
// What it keeps: the 3D world (korvid/render/world3.h) and the GPU's copy of it, grown by
// doubling as the sprite tables are; the world target (RGBA16F) and its depth (D32F,
// reverse-Z), made at the window's size on the first frame with a view; the compute
// pipelines of the cull (cull3.dxil.zip), eight mesh pipelines (opaque and mask, one- and
// two-sided, for each vertex format: mesh3.dxil.zip), the sky (sky3.dxil.zip) and the
// composite (composite3.dxil.zip). The core's frame calls frame3 at its points
// (korvid/render/core/core.h, "the 3D pass"):
//
//   Begin      a frame of the world begins: the draw order made again if it must be; whether
//              a view draws, and its layer
//   Uploads    the rows that changed (instances, materials, meshes, groups, the draw order,
//              geometry), copied out of the frame ring
//   Compute    the view block, the frame's light table and its joint matrices written; the
//              counts cleared; cull (which chooses each row's point lights), scan, scatter
//   World      the world target's pass: the groups drawn, one ExecuteIndirect per pipeline;
//              then the sky where nothing was; the samples resolved
//   Composite  one triangle into the pass that draws the world layer; then the debug lines
//   Destroy    everything above, the device idle
//
// Where it differs from Vulkan's, as the sprite pass does:
//   - Bindings are registers (render3_common.slangh's KV_REG): the cull has one root
//     signature, which binds the tables it writes as UAVs, and the meshes and the sky another,
//     which binds what they read of those as SRVs. Every table is a root descriptor, an
//     address: a table that grows is rebound, nothing rewritten.
//   - The vertex shader cannot see the indirect draw's base instance (SV_StartInstanceLocation
//     is SM 6.8), so the order the scatter wrote is also an instance-rate vertex buffer
//     (mesh3.slang's ROW), as the sprites' sorted rows are.
//   - Clip space is y up: the view block's projection is negated in y here, and its inverse's
//     second column with it (the sky's directions); the frustum's planes are the same planes.
//   - No command fills a buffer: the groups' counts are cleared by a copy from zeros.
//   - A resolve is a command of its own: the samples' average into the target, and their
//     nearest depth (the maximum, reverse-Z) into the depth the debug lines test against.
//   - The materials' samplers live in the renderer's one sampler heap, after the sprites' two.
//     D3D12 has no anisotropic filter that magnifies by nearest: a trilinear map magnified
//     Nearest is filtered between levels without anisotropy.
#include "renderer_internal.h"
#include "korvid/render/world3.h"
#include "korvid/core/memory.h"
#include <float.h>
#include <new>
#include <string.h>

namespace kv { namespace KV_RB_NS {

namespace {

static_assert(kSamplers3D == kR3Samplers, "the sampler heap's room for the materials' samplers (renderer_internal.h)");

constexpr DXGI_FORMAT kWorldFormat   = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT kDepthTypeless = DXGI_FORMAT_R32_TYPELESS; // a depth target that is also read
constexpr DXGI_FORMAT kDepthFormat   = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT kDepthRead     = DXGI_FORMAT_R32_FLOAT;
constexpr DXGI_FORMAT kOutputFormat  = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; // the swapchain's views, and the post target
constexpr u32         kDrawStride    = 5 * sizeof(u32);                 // D3D12_DRAW_INDEXED_ARGUMENTS
static_assert(sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) == kDrawStride, "the scan writes D3D12_DRAW_INDEXED_ARGUMENTS");

constexpr D3D12_RESOURCE_STATES kShaderRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kUav        = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

// The cull's root signature (cull3.slang), in order. The registers are render3_common.slangh's.
enum CullRoot : u32 {
    kCullInstances, // t0
    kCullMeshes,    // t2
    kCullGroups,    // t3
    kCullDrawOrder, // t4
    kCullView,      // t11
    kCullLights,    // t13
    kCullCounts,    // u5
    kCullStarts,    // u6
    kCullRanks,     // u7
    kCullOrder,     // u8
    kCullMatrices,  // u9
    kCullIndirect,  // u10
    kCullInstanceLights, // u14
    kCullRootCount
};

// The meshes' and the sky's (mesh3.slang, sky3.slang).
enum MeshRoot : u32 {
    kMeshInstances, // t0
    kMeshMaterials, // t1
    kMeshMeshes,    // t2
    kMeshGroups,    // t3
    kMeshMatrices,  // t9
    kMeshView,      // t11
    kMeshLights,    // t13
    kMeshInstanceLights, // t14
    kMeshPalette,   // t15
    kMeshSkin,      // t16
    kMeshTextures,  // t0, space1: the frame's bindless table
    kMeshSamplers,  // s2 to s55: the materials' samplers, a table
    kMeshRootCount
};

enum CompositeRoot : u32 { kCompPush /* b0 */, kCompWorld /* t0, a table */, kCompRootCount };
enum DebugRoot : u32 { kDebugPush /* b0 */, kDebugLines /* t0 */, kDebugView /* t1 */, kDebugDepth /* t2, a table */, kDebugRootCount };

// A target: its resource and the state it was last left in.
struct Image3 {
    ID3D12Resource*       resource = nullptr;
    D3D12_RESOURCE_STATES state    = D3D12_RESOURCE_STATE_COMMON;
};

struct R3 {
    RenderWorld3 world;
    bool ready = false, failed = false;

    // The tables, on the GPU's heap; capacities in rows.
    Buffer instances, materials, meshes, groups, draw_order, counts, starts, ranks, order, matrices, indirect, vertices, indices, qvertices;
    Buffer instance_lights;        // uint4 a row: the cull's four point lights
    Buffer qskin;                  // the skin stream beside the quantized vertices, a uint2 each
    Buffer zeros;                  // upload heap, as long as the counts: what clears them
    u32    cap_instances = 0, cap_groups = 0, cap_draws = 0, cap_vertices = 0, cap_indices = 0, cap_qvertices = 0;
    Buffer views[kFramesInFlight];    // upload heap: GpuView3
    Buffer lights[kFramesInFlight];   // upload heap: the GpuLight3 table, kR3MaxLights rows
    Buffer palettes[kFramesInFlight]; // upload heap: joint matrices (3D slice 4), kR3MaxPalette rows of three float4
    bool   upload_groups = true, upload_draws = true, upload_all_materials = true;

    ID3D12RootSignature*    cull_root = nullptr;
    ID3D12RootSignature*    mesh_root = nullptr;
    ID3D12RootSignature*    comp_root = nullptr;
    ID3D12CommandSignature* draw_signature = nullptr; // ExecuteIndirect: one indexed draw per command
    ShaderBlob              cs_blobs[3];              // cs_cull, cs_scan, cs_scatter
    ShaderBlob              mesh_blobs[4];            // vs_mesh, vs_mesh_q, fs_opaque, fs_mask
    ShaderBlob              sky_blobs[2], comp_blobs[2];
    ID3D12PipelineState*    cs_cull = nullptr, *cs_scan = nullptr, *cs_scatter = nullptr;
    ID3D12PipelineState*    pipes[kR3Pipelines] = {};
    ID3D12PipelineState*    sky = nullptr;
    ID3D12PipelineState*    composite = nullptr;

#if KV_DEV
    // Debug lines: their own root signature (the lines, the view, the world's depth).
    ID3D12RootSignature* debug_root = nullptr;
    ShaderBlob           debug_blobs[2];
    ID3D12PipelineState* debug_pipe = nullptr;
    Buffer               debug_lines[kFramesInFlight];
#endif

    ID3D12DescriptorHeap* rtv_heap = nullptr; // the target, then its samples
    ID3D12DescriptorHeap* dsv_heap = nullptr; // the depth, then its samples
    u32        rtv_step = 0, dsv_step = 0;
    Image3     target, depth;       // single-sampled: what the composite and debug3 read
    Image3     ms_target, ms_depth; // multisampled, resolved into the two above; none at 1 sample
    u32        samples = 1;         // the mesh and sky pipelines' and the multisampled images' count
    u32        width = 0, height = 0;
    bool       drawing = false;     // this frame draws a view
    bool       warned_depth = false;
    u32        warned_unorm = 0;    // texture slots whose UNORM format was logged (a few)
};

R3* g_r3 = nullptr; // one renderer a process

// ---- resources ------------------------------------------------------------------------------

bool make_table(Renderer* r, Buffer& b, u64 bytes, bool uav, const char* name) {
    if (b.resource) rb_defer_destroy_buffer(r, b);
    return rb_create_buffer(r, D3D12_HEAP_TYPE_DEFAULT, bytes < 16 ? 16 : bytes, uav, b, name);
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
    if (w.instances.len > s.cap_instances || !s.instances.resource) {
        s.cap_instances = grown(s.cap_instances, w.instances.len, 1024);
        u64 n = s.cap_instances;
        if (!make_table(r, s.instances, n * sizeof(GpuInstance3), false, "3d instances") ||
            !make_table(r, s.ranks, n * 4, true, "3d ranks") || !make_table(r, s.order, n * 4, true, "3d order") ||
            !make_table(r, s.matrices, n * 48, true, "3d matrices") || !make_table(r, s.instance_lights, n * 16, true, "3d instance lights"))
            return false;
        w.instance_dirty.resize_fill((s.cap_instances + 63) / 64, 0);
        for (u32 i = 0; i < (w.instances.len + 63) / 64; ++i) w.instance_dirty[i] = ~0ull;
    }
    if (w.groups.len > s.cap_groups || !s.groups.resource) {
        s.cap_groups = grown(s.cap_groups, w.groups.len, 256);
        u64 n = s.cap_groups;
        if (!make_table(r, s.groups, n * sizeof(GpuGroup3), false, "3d groups") ||
            !make_table(r, s.counts, n * 4, true, "3d counts") || !make_table(r, s.starts, n * 4, true, "3d starts"))
            return false;
        if (s.zeros.resource) rb_defer_destroy_buffer(r, s.zeros);
        if (!rb_create_buffer(r, D3D12_HEAP_TYPE_UPLOAD, n * 4, false, s.zeros, "3d zeros")) return false;
        memset(s.zeros.mapped, 0, (usize)(n * 4));
        s.upload_groups = true;
    }
    if (w.draw_order.len > s.cap_draws || !s.draw_order.resource) {
        s.cap_draws = grown(s.cap_draws, w.draw_order.len, 256);
        u64 n = s.cap_draws;
        if (!make_table(r, s.draw_order, n * 4, false, "3d draw order") || !make_table(r, s.indirect, n * kDrawStride, true, "3d draws"))
            return false;
        s.upload_draws = true;
    }
    if (!s.materials.resource) {
        if (!make_table(r, s.materials, (u64)kR3MaxMaterials * sizeof(GpuMaterial3), false, "3d materials") ||
            !make_table(r, s.meshes, (u64)kR3MaxMeshes * sizeof(GpuMesh3), false, "3d meshes"))
            return false;
    }
    if (w.vertices.len > s.cap_vertices || !s.vertices.resource) {
        s.cap_vertices = grown(s.cap_vertices, w.vertices.len, 4096);
        if (!make_table(r, s.vertices, (u64)s.cap_vertices * sizeof(Vertex3), false, "3d vertices")) return false;
        w.vertices_dirty_a = 0;
        w.vertices_dirty_b = w.vertices.len;
    }
    if (w.qvertices.len > s.cap_qvertices || !s.qvertices.resource) {
        s.cap_qvertices = grown(s.cap_qvertices, w.qvertices.len, 4096);
        if (!make_table(r, s.qvertices, (u64)s.cap_qvertices * sizeof(Vertex3Q), false, "3d quantized vertices") ||
            !make_table(r, s.qskin, (u64)s.cap_qvertices * sizeof(SkinVertex3), false, "3d skin stream"))
            return false;
        if (w.skinned_meshes) { w.qskin_dirty_a = 0; w.qskin_dirty_b = w.qskin.len; } // a new table: the skinned runs again
        w.qvertices_dirty_a = 0;
        w.qvertices_dirty_b = w.qvertices.len;
    }
    if (w.indices.len > s.cap_indices || !s.indices.resource) {
        s.cap_indices = grown(s.cap_indices, w.indices.len, 8192);
        if (!make_table(r, s.indices, (u64)s.cap_indices * 4, false, "3d indices")) return false;
        w.indices_dirty_a = 0;
        w.indices_dirty_b = w.indices.len;
    }
    return true;
}

void image_to(ID3D12GraphicsCommandList* cmd, Image3& img, D3D12_RESOURCE_STATES to) {
    if (!img.resource || img.state == to) return;
    rb_transition(cmd, img.resource, img.state, to);
    img.state = to;
}

D3D12_CPU_DESCRIPTOR_HANDLE rtv_of(const R3& s, u32 i) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = s.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (SIZE_T)i * s.rtv_step;
    return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE dsv_of(const R3& s, u32 i) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = s.dsv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (SIZE_T)i * s.dsv_step;
    return h;
}

// A target of the world's: color or depth, at `samples`. Its view is written at `index` of the
// heap of its kind.
bool make_image(Renderer* r, R3& s, Image3& img, bool is_depth, u32 width, u32 height, u32 samples, u32 index, const char* name) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width            = width;
    rd.Height           = height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels        = 1;
    rd.Format           = is_depth ? kDepthTypeless : kWorldFormat;
    rd.SampleDesc.Count = samples;
    rd.Flags            = is_depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{}; // reverse-Z: far is 0; the color's is whatever the view clears to (the mismatch is not reported)
    cv.Format = is_depth ? kDepthFormat : kWorldFormat;
    img.state = is_depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D_CHECK(r->device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, img.state, &cv, IID_PPV_ARGS(&img.resource)));
    rb_name(img.resource, name);
    if (is_depth) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format        = kDepthFormat;
        dv.ViewDimension = samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
        r->device->CreateDepthStencilView(img.resource, &dv, dsv_of(s, index));
    } else {
        r->device->CreateRenderTargetView(img.resource, nullptr, rtv_of(s, index));
    }
    return true;
}

void retire_image(Renderer* r, Image3& img) {
    rb_defer_release(r, img.resource);
    img = Image3{};
}

// The targets for an output of this size and samples: made again when either moved.
bool fit_targets(Renderer* r, R3& s, u32 width, u32 height) {
    bool ms = s.samples > 1;
    if (s.target.resource && s.width == width && s.height == height && (s.ms_target.resource != nullptr) == ms) return true;
    if (s.target.resource) { retire_image(r, s.target); retire_image(r, s.depth); }
    if (s.ms_target.resource) { retire_image(r, s.ms_target); retire_image(r, s.ms_depth); }
    if (!make_image(r, s, s.target, false, width, height, 1, 0, "world3 target") || !make_image(r, s, s.depth, true, width, height, 1, 0, "world3 depth"))
        return false;
    if (ms && (!make_image(r, s, s.ms_target, false, width, height, s.samples, 1, "world3 target (samples)") ||
               !make_image(r, s, s.ms_depth, true, width, height, s.samples, 1, "world3 depth (samples)")))
        return false;
    s.width  = width;
    s.height = height;
    KV_INFO("d3d12", "world3 target %ux%u, %u samples", width, height, s.samples);
    return true;
}

// ---- pipelines ------------------------------------------------------------------------------

// The materials' samplers: mag (nearest, linear) x min (nearest, linear from level 0,
// trilinear and anisotropic) x wrap s x wrap t (repeat, clamp, mirror), in rw3_sampler_of's
// order, after the sprites' two in the renderer's sampler heap.
void make_samplers(Renderer* r) {
    const D3D12_TEXTURE_ADDRESS_MODE wraps[3] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR};
    u32 step = r->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    for (u32 mag = 0; mag < 2; ++mag)
        for (u32 min = 0; min < 3; ++min)
            for (u32 ws = 0; ws < 3; ++ws)
                for (u32 wt = 0; wt < 3; ++wt) {
                    D3D12_SAMPLER_DESC sd{};
                    D3D12_FILTER_TYPE lin = D3D12_FILTER_TYPE_LINEAR, pt = D3D12_FILTER_TYPE_POINT;
                    // Anisotropic implies linear everywhere: only a map magnified Linear takes it.
                    if (min == 2 && mag) sd.Filter = D3D12_FILTER_ANISOTROPIC;
                    else sd.Filter = D3D12_ENCODE_BASIC_FILTER(min ? lin : pt, mag ? lin : pt, min == 2 ? lin : pt, D3D12_FILTER_REDUCTION_TYPE_STANDARD);
                    sd.AddressU       = wraps[ws];
                    sd.AddressV       = wraps[wt];
                    sd.AddressW       = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                    sd.MaxAnisotropy  = min == 2 && mag ? 8 : 1;
                    sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
                    sd.MinLOD         = 0.0f;
                    sd.MaxLOD         = min == 2 ? FLT_MAX : 0.0f; // nearest and linear read level 0 alone
                    D3D12_CPU_DESCRIPTOR_HANDLE h = r->sampler_heap->GetCPUDescriptorHandleForHeapStart();
                    h.ptr += (SIZE_T)(kSamplers2D + ((mag * 3 + min) * 3 + ws) * 3 + wt) * step;
                    r->device->CreateSampler(&sd, h);
                }
}

void root_view(D3D12_ROOT_PARAMETER1& p, bool uav, u32 reg, D3D12_SHADER_VISIBILITY vis = D3D12_SHADER_VISIBILITY_ALL) {
    p.ParameterType             = uav ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV;
    p.Descriptor.ShaderRegister = reg;
    // A table changes between its writer's pass and its readers', never while one of them runs.
    p.Descriptor.Flags          = uav ? D3D12_ROOT_DESCRIPTOR_FLAG_NONE : D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
    p.ShaderVisibility          = vis;
}

void root_constants(D3D12_ROOT_PARAMETER1& p, u32 words, D3D12_SHADER_VISIBILITY vis) {
    p.ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p.Constants.ShaderRegister = 0;
    p.Constants.Num32BitValues = words;
    p.ShaderVisibility         = vis;
}

void root_table(D3D12_ROOT_PARAMETER1& p, const D3D12_DESCRIPTOR_RANGE1* range) {
    p.ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p.DescriptorTable.NumDescriptorRanges = 1;
    p.DescriptorTable.pDescriptorRanges   = range;
    p.ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
}

bool make_roots(Renderer* r, R3& s) {
    make_samplers(r);
    {
        D3D12_ROOT_PARAMETER1 p[kCullRootCount]{};
        root_view(p[kCullInstances], false, 0);
        root_view(p[kCullMeshes], false, 2);
        root_view(p[kCullGroups], false, 3);
        root_view(p[kCullDrawOrder], false, 4);
        root_view(p[kCullView], false, 11);
        root_view(p[kCullLights], false, 13);
        root_view(p[kCullCounts], true, 5);
        root_view(p[kCullStarts], true, 6);
        root_view(p[kCullRanks], true, 7);
        root_view(p[kCullOrder], true, 8);
        root_view(p[kCullMatrices], true, 9);
        root_view(p[kCullIndirect], true, 10);
        root_view(p[kCullInstanceLights], true, 14);
        D3D12_ROOT_SIGNATURE_DESC1 rs{};
        rs.NumParameters = kCullRootCount;
        rs.pParameters   = p;
        if (!(s.cull_root = rb_make_root_signature(r, rs, "cull3"))) return false;
    }
    {
        D3D12_ROOT_PARAMETER1 p[kMeshRootCount]{};
        root_view(p[kMeshInstances], false, 0);
        root_view(p[kMeshMaterials], false, 1);
        root_view(p[kMeshMeshes], false, 2);
        root_view(p[kMeshGroups], false, 3);
        root_view(p[kMeshMatrices], false, 9);
        root_view(p[kMeshView], false, 11);
        root_view(p[kMeshLights], false, 13);
        root_view(p[kMeshInstanceLights], false, 14);
        root_view(p[kMeshPalette], false, 15);
        root_view(p[kMeshSkin], false, 16);
        D3D12_DESCRIPTOR_RANGE1 textures{};
        textures.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        textures.NumDescriptors     = UINT_MAX; // the sprites' bindless table, unbounded
        textures.BaseShaderRegister = 0;
        textures.RegisterSpace      = 1;
        textures.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
        root_table(p[kMeshTextures], &textures);
        D3D12_DESCRIPTOR_RANGE1 samplers{};
        samplers.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        samplers.NumDescriptors     = kR3Samplers;
        samplers.BaseShaderRegister = kSamplers2D; // s2 on
        root_table(p[kMeshSamplers], &samplers);
        D3D12_ROOT_SIGNATURE_DESC1 rs{};
        rs.NumParameters = kMeshRootCount;
        rs.pParameters   = p;
        rs.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        if (!(s.mesh_root = rb_make_root_signature(r, rs, "mesh3"))) return false;
    }
    {
        // The composite's: its push block, and the world target, read by Load (no sampler).
        D3D12_ROOT_PARAMETER1 p[kCompRootCount]{};
        root_constants(p[kCompPush], 4, D3D12_SHADER_VISIBILITY_PIXEL);
        D3D12_DESCRIPTOR_RANGE1 world{};
        world.RangeType      = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        world.NumDescriptors = 1;
        root_table(p[kCompWorld], &world);
        D3D12_ROOT_SIGNATURE_DESC1 rs{};
        rs.NumParameters = kCompRootCount;
        rs.pParameters   = p;
        if (!(s.comp_root = rb_make_root_signature(r, rs, "composite3"))) return false;
    }
    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC cs{};
    cs.ByteStride       = kDrawStride;
    cs.NumArgumentDescs = 1;
    cs.pArgumentDescs   = &arg;
    D3D_CHECK(r->device->CreateCommandSignature(&cs, nullptr, IID_PPV_ARGS(&s.draw_signature)));

    D3D12_DESCRIPTOR_HEAP_DESC rh{};
    rh.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rh.NumDescriptors = 2;
    D3D_CHECK(r->device->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&s.rtv_heap)));
    rh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    D3D_CHECK(r->device->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&s.dsv_heap)));
    s.rtv_step = r->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    s.dsv_step = r->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    return true;
}

ID3D12PipelineState* make_compute(Renderer* r, R3& s, const ShaderBlob& cs, const char* label) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = s.cull_root;
    d.CS             = cs.code();
    ID3D12PipelineState* out = nullptr;
    HRESULT hr = r->device->CreateComputePipelineState(&d, IID_PPV_ARGS(&out));
    if (FAILED(hr)) { KV_ERROR("d3d12", "compute pipeline %s: %s", label, hr_name(hr)); rb_drain_messages(r); return nullptr; }
    rb_name(out, label);
    return out;
}

D3D12_RENDER_TARGET_BLEND_DESC blend_none() {
    D3D12_RENDER_TARGET_BLEND_DESC b{};
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_ONE;
    b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_ZERO;
    b.LogicOp = D3D12_LOGIC_OP_NOOP;
    return b;
}

// Blended over what is there: the source by `src` (one: premultiplied), the rest by one minus
// the source's alpha.
D3D12_RENDER_TARGET_BLEND_DESC blend_over(D3D12_BLEND src) {
    D3D12_RENDER_TARGET_BLEND_DESC b = blend_none();
    b.BlendEnable    = TRUE;
    b.SrcBlend       = src;
    b.DestBlend      = D3D12_BLEND_INV_SRC_ALPHA;
    b.SrcBlendAlpha  = D3D12_BLEND_ONE;
    b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    return b;
}

// A graphics pipeline: two stages, a vertex layout or none, a depth attachment or none.
// mesh: 0 none (a full-screen triangle, the lines), 1 Vertex3, 2 Vertex3Q; either with the
// order beside it, a row an instance. sky: no vertex layout, tested for equality with the
// cleared depth and not written.
ID3D12PipelineState* make_graphics(Renderer* r, ID3D12RootSignature* root, const ShaderBlob& vs, const ShaderBlob& fs, u32 mesh, bool cull,
                                   DXGI_FORMAT color_format, const D3D12_RENDER_TARGET_BLEND_DESC& blend, const char* label, bool sky = false,
                                   u32 samples = 1) {
    const D3D12_INPUT_CLASSIFICATION pv = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
    const D3D12_INPUT_ELEMENT_DESC va[5] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, pv, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, pv, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, pv, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, pv, 0},
        {"ROW", 0, DXGI_FORMAT_R32_UINT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
    };
    const D3D12_INPUT_ELEMENT_DESC vq[7] = {
        {"POSITION", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, 0, pv, 0},
        {"NORMAL", 0, DXGI_FORMAT_R16G16_SNORM, 0, 8, pv, 0},
        {"TANGENT", 0, DXGI_FORMAT_R16G16_SNORM, 0, 12, pv, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 0, 16, pv, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R16G16_FLOAT, 0, 20, pv, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, pv, 0},
        {"ROW", 0, DXGI_FORMAT_R32_UINT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature                        = root;
    d.VS                                    = vs.code();
    d.PS                                    = fs.code();
    d.BlendState.RenderTarget[0]            = blend;
    d.SampleMask                            = UINT_MAX;
    d.RasterizerState.FillMode              = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode              = cull ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = TRUE; // as Vulkan's: the projection's y flip and clip space's cancel on screen
    d.RasterizerState.DepthClipEnable       = TRUE;
    d.RasterizerState.MultisampleEnable     = samples > 1;
    if (mesh == 1) d.InputLayout = {va, 5};
    if (mesh == 2) d.InputLayout = {vq, 7};
    d.DepthStencilState.DepthEnable    = mesh || sky;
    d.DepthStencilState.DepthWriteMask = mesh ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    d.DepthStencilState.DepthFunc      = sky ? D3D12_COMPARISON_FUNC_EQUAL : D3D12_COMPARISON_FUNC_GREATER; // reverse-Z: nearer is greater
    d.PrimitiveTopologyType            = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets                 = 1;
    d.RTVFormats[0]                    = color_format;
    d.DSVFormat                        = mesh || sky ? kDepthFormat : DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count                 = samples;
    ID3D12PipelineState* out = nullptr;
    HRESULT hr = r->device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&out));
    if (FAILED(hr)) { KV_ERROR("d3d12", "pipeline %s: %s", label, hr_name(hr)); rb_drain_messages(r); return nullptr; }
    rb_name(out, label);
    return out;
}

// The pipelines that draw into the world target, at its samples.
bool make_world_pipelines(Renderer* r, R3& s) {
    static const char* const names[kR3Pipelines] = {"mesh3 opaque", "mesh3 opaque two-sided", "mesh3 mask", "mesh3 mask two-sided",
                                                    "mesh3q opaque", "mesh3q opaque two-sided", "mesh3q mask", "mesh3q mask two-sided"};
    for (u32 p = 0; p < kR3Pipelines; ++p) {
        bool q = p >= 4;
        s.pipes[p] = make_graphics(r, s.mesh_root, s.mesh_blobs[q ? 1 : 0], s.mesh_blobs[(p & 2) ? 3 : 2], q ? 2 : 1, (p & 1) == 0, kWorldFormat,
                                   blend_none(), names[p], false, s.samples);
        if (!s.pipes[p]) return false;
    }
    s.sky = make_graphics(r, s.mesh_root, s.sky_blobs[0], s.sky_blobs[1], 0, false, kWorldFormat, blend_none(), "sky3", true, s.samples);
    return s.sky != nullptr;
}

bool make_pipelines(Renderer* r, R3& s) {
    static const char* const cull[3] = {"cs_cull", "cs_scan", "cs_scatter"};
    static const char* const mesh[4] = {"vs_mesh", "vs_mesh_q", "fs_opaque", "fs_mask"};
    static const char* const sky[2]  = {"vs_sky", "fs_sky"};
    static const char* const comp[2] = {"vs_composite", "fs_composite"};
    if (!rb_load_shader_entries(r, "cull3.dxil.zip", cull, s.cs_blobs, 3) || !rb_load_shader_entries(r, "mesh3.dxil.zip", mesh, s.mesh_blobs, 4) ||
        !rb_load_shader_entries(r, "sky3.dxil.zip", sky, s.sky_blobs, 2) || !rb_load_shader_entries(r, "composite3.dxil.zip", comp, s.comp_blobs, 2))
        return false;
    ID3D12PipelineState** cs[3] = {&s.cs_cull, &s.cs_scan, &s.cs_scatter};
    for (u32 i = 0; i < 3; ++i)
        if (!(*cs[i] = make_compute(r, s, s.cs_blobs[i], cull[i]))) return false;
    // The composite draws into the swapchain's views' format (the post target has the same).
    s.composite = make_graphics(r, s.comp_root, s.comp_blobs[0], s.comp_blobs[1], 0, false, kOutputFormat, blend_over(D3D12_BLEND_ONE), "composite3");
    return s.composite && make_world_pipelines(r, s);
}

// The samples a view asks for, as the device has them for the target and its depth: the most
// it takes at or below.
u32 samples_for(Renderer* r, u32 asked) {
    u32 n = asked >= 8 ? 8 : asked >= 4 ? 4 : asked >= 2 ? 2 : 1;
    for (; n > 1; n /= 2) {
        bool ok = true;
        const DXGI_FORMAT formats[2] = {kWorldFormat, kDepthFormat};
        for (DXGI_FORMAT fmt : formats) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{};
            q.Format      = fmt;
            q.SampleCount = n;
            ok = ok && SUCCEEDED(r->device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof q)) && q.NumQualityLevels > 0;
        }
        if (ok) break;
    }
    return n;
}

// The world pipelines and targets at the view's samples: made again when they move.
bool fit_samples(Renderer* r, R3& s, u32 asked) {
    u32 n = samples_for(r, asked);
    if (n == s.samples) return true;
    for (ID3D12PipelineState*& p : s.pipes) { rb_defer_release(r, p); p = nullptr; }
    rb_defer_release(r, s.sky);
    s.sky = nullptr;
    s.samples = n;
    return make_world_pipelines(r, s);
}

bool make_ready(Renderer* r, R3& s) {
    if (s.ready || s.failed) return s.ready;
    s.failed = true;
    if (!make_roots(r, s) || !make_pipelines(r, s)) { KV_ERROR("d3d12", "the 3D path could not be made: no 3D view is drawn"); return false; }
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        if (!rb_create_buffer(r, D3D12_HEAP_TYPE_UPLOAD, sizeof(GpuView3), false, s.views[i], "3d view") ||
            !rb_create_buffer(r, D3D12_HEAP_TYPE_UPLOAD, (u64)kR3MaxLights * sizeof(GpuLight3), false, s.lights[i], "3d lights") ||
            !rb_create_buffer(r, D3D12_HEAP_TYPE_UPLOAD, (u64)kR3MaxPalette * 48, false, s.palettes[i], "3d palette"))
            return false;
    }
    s.failed = false;
    s.ready = true;
    return true;
}

void destroy_now(R3& s) {
    Buffer* bufs[] = {&s.instances, &s.materials, &s.meshes, &s.groups, &s.draw_order, &s.counts, &s.starts, &s.ranks, &s.order,
                      &s.matrices, &s.indirect, &s.vertices, &s.indices, &s.qvertices, &s.instance_lights, &s.qskin, &s.zeros};
    for (Buffer* b : bufs) rb_destroy_buffer(*b);
    for (Buffer& b : s.views) rb_destroy_buffer(b);
    for (Buffer& b : s.lights) rb_destroy_buffer(b);
    for (Buffer& b : s.palettes) rb_destroy_buffer(b);
    Image3* images[] = {&s.target, &s.depth, &s.ms_target, &s.ms_depth};
    for (Image3* i : images) rb_release(i->resource);
    ID3D12PipelineState** pipes[] = {&s.cs_cull, &s.cs_scan, &s.cs_scatter, &s.composite, &s.sky};
    for (ID3D12PipelineState** p : pipes) rb_release(*p);
    for (ID3D12PipelineState*& p : s.pipes) rb_release(p);
    for (ShaderBlob& b : s.cs_blobs) rb_free_shader(b);
    for (ShaderBlob& b : s.mesh_blobs) rb_free_shader(b);
    for (ShaderBlob& b : s.sky_blobs) rb_free_shader(b);
    for (ShaderBlob& b : s.comp_blobs) rb_free_shader(b);
    rb_release(s.draw_signature);
    rb_release(s.cull_root);
    rb_release(s.mesh_root);
    rb_release(s.comp_root);
    rb_release(s.rtv_heap);
    rb_release(s.dsv_heap);
#if KV_DEV
    for (Buffer& b : s.debug_lines) rb_destroy_buffer(b);
    rb_release(s.debug_pipe);
    rb_release(s.debug_root);
    for (ShaderBlob& b : s.debug_blobs) rb_free_shader(b);
#endif
}

// ---- the frame ------------------------------------------------------------------------------

// Stages `bytes` from `src` into `dst` at `offset` through the frame ring. False when the
// ring could not hold it.
bool copy_in(Renderer* r, FrameInFlight& f, Buffer& dst, u64 offset, const void* src, u64 bytes) {
    if (!bytes) return true;
    RingSpan span = rc_ring_alloc(r, bytes, 16);
    if (!span.ptr) return false;
    memcpy(span.ptr, src, bytes);
    rb_transition(f.cmd, dst, D3D12_RESOURCE_STATE_COPY_DEST);
    f.cmd->CopyBufferRegion(dst.resource, offset, span.buffer.resource, span.offset, bytes);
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
            KV_WARN("d3d12", "texture '%s' is in a color slot but RGBA8_UNORM: read as it is, not decoded from sRGB", name_str(r->textures.items[slot].name));
        }
    }
}

// Each table the uploads write, in the state the frame reads it in. The last frame left them
// so; a table the uploads copied into went to COPY_DEST (copy_in) and comes back here.
void tables_readable(R3& s, ID3D12GraphicsCommandList* cmd) {
    rb_transition(cmd, s.instances, kShaderRead);
    rb_transition(cmd, s.materials, kShaderRead);
    rb_transition(cmd, s.meshes, kShaderRead);
    rb_transition(cmd, s.groups, kShaderRead);
    rb_transition(cmd, s.draw_order, kShaderRead);
    rb_transition(cmd, s.qskin, kShaderRead);
    rb_transition(cmd, s.vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    rb_transition(cmd, s.qvertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    rb_transition(cmd, s.indices, D3D12_RESOURCE_STATE_INDEX_BUFFER);
}

void uploads(Renderer* r, R3& s, FrameInFlight& f) {
    RenderWorld3& w = s.world;
    ID3D12GraphicsCommandList* cmd = f.cmd;
    bool ok = true;
    // A run of a table's rows, staged in the ring by `stage` and copied to their place.
    auto rows_in = [&](Buffer& table, u32 a, u32 b, u64 stride, auto stage) {
        u64 bytes = (u64)(b - a) * stride;
        RingSpan span = rc_ring_alloc(r, bytes, 16);
        if (!span.ptr) { ok = false; return; }
        stage(span.ptr);
        rb_transition(cmd, table, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyBufferRegion(table.resource, (u64)a * stride, span.buffer.resource, span.offset, bytes);
    };
    u32 rows = rw_dirty_runs(w.instance_dirty, w.instances.len, 32, [&](u32 a, u32 b) {
        rows_in(s.instances, a, b, sizeof(GpuInstance3), [&](void* p) { rw3_stage_instances(w, a, b, (GpuInstance3*)p); });
    });
    w.rows_uploaded += rows;
    KV_COUNTER("3d rows uploaded", rows);
    if (s.upload_all_materials) {
        for (u32 i = 0; i < w.materials.len; ++i) { u32 word = i / 64; if (word >= w.material_dirty.len) w.material_dirty.resize_fill(word + 1, 0); w.material_dirty[word] |= 1ull << (i % 64); }
        s.upload_all_materials = false;
    }
    rw_dirty_runs(w.material_dirty, w.materials.len, 8, [&](u32 a, u32 b) {
        rows_in(s.materials, a, b, sizeof(GpuMaterial3), [&](void* p) {
            GpuMaterial3* dst = (GpuMaterial3*)p;
            for (u32 i = a; i < b; ++i) {
                u32 slots[kR3Maps] = {};
                if (w.materials.is_alive(i)) material_slots(r, s, w.materials.items[i].desc, slots);
                rw3_material_row(w, i, slots, dst[i - a]);
            }
        });
    });
    rw_dirty_runs(w.mesh_dirty, w.meshes.len, 8, [&](u32 a, u32 b) {
        rows_in(s.meshes, a, b, sizeof(GpuMesh3), [&](void* p) { for (u32 i = a; i < b; ++i) rw3_mesh_row(w, i, ((GpuMesh3*)p)[i - a]); });
    });
    if (w.groups_dirty || s.upload_groups) {
        if (w.groups.len)
            rows_in(s.groups, 0, w.groups.len, sizeof(GpuGroup3), [&](void* p) { for (u32 g = 0; g < w.groups.len; ++g) rw3_group_row(w, g, ((GpuGroup3*)p)[g]); });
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
    if (!ok) KV_ERROR("d3d12", "the frame ring could not hold the 3D uploads: some rows are a frame late");
    tables_readable(s, cmd);
}

void compute(Renderer* r, R3& s, FrameInFlight& f, const RenderView& view) {
    RenderWorld3& w = s.world;
    ID3D12GraphicsCommandList* cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    u32 lights = rw3_light_table(w, view.alpha, (GpuLight3*)s.lights[fi].mapped, kR3MaxLights);
    GpuView3 block;
    rw3_view_block(w, (f32)f.width / (f32)(f.height ? f.height : 1), view.alpha, lights, block);
    // D3D12's clip space has y up: the projection's y row the other way, and with it the
    // second column of the inverse.
    for (u32 c = 0; c < 4; ++c) {
        block.view_proj[c * 4 + 1] = -block.view_proj[c * 4 + 1];
        block.inv_view_proj[4 + c] = -block.inv_view_proj[4 + c];
    }
    block.forward[3] = (f32)s.samples;
    if (w.view.env.sky == Sky3::Cubemap)
        for (u32 k = 0; k < 6; ++k) block.sky_slots[k] = w.view.env.sky_faces[k].is_null() ? 0 : renderer_texture_slot(r, w.view.env.sky_faces[k]);
    memcpy(s.views[fi].mapped, &block, sizeof block);
    rw3_palette_rows(w, (f32*)s.palettes[fi].mapped, kR3MaxPalette);

    rb_label_begin(r, cmd, "cull3");
    // The groups' visible counts start at zero.
    rb_transition(cmd, s.counts, D3D12_RESOURCE_STATE_COPY_DEST);
    cmd->CopyBufferRegion(s.counts.resource, 0, s.zeros.resource, 0, (u64)s.cap_groups * 4);
    Buffer* written[] = {&s.counts, &s.starts, &s.ranks, &s.order, &s.matrices, &s.indirect, &s.instance_lights};
    for (Buffer* b : written)
        if (b->state != kUav) rb_transition(cmd, *b, kUav); // (already one: nothing of last frame's is pending in this list)
    cmd->SetComputeRootSignature(s.cull_root);
    cmd->SetComputeRootShaderResourceView(kCullInstances, s.instances.gpu());
    cmd->SetComputeRootShaderResourceView(kCullMeshes, s.meshes.gpu());
    cmd->SetComputeRootShaderResourceView(kCullGroups, s.groups.gpu());
    cmd->SetComputeRootShaderResourceView(kCullDrawOrder, s.draw_order.gpu());
    cmd->SetComputeRootShaderResourceView(kCullView, s.views[fi].gpu());
    cmd->SetComputeRootShaderResourceView(kCullLights, s.lights[fi].gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullCounts, s.counts.gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullStarts, s.starts.gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullRanks, s.ranks.gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullOrder, s.order.gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullMatrices, s.matrices.gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullIndirect, s.indirect.gpu());
    cmd->SetComputeRootUnorderedAccessView(kCullInstanceLights, s.instance_lights.gpu());
    // Every UAV's writes before the next dispatch's reads: Vulkan's compute-to-compute barrier.
    auto uav_barrier = [&] {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        cmd->ResourceBarrier(1, &b);
    };
    u32 blocks = (w.instances.len + kR3Group - 1) / kR3Group;
    if (blocks) {
        cmd->SetPipelineState(s.cs_cull);
        cmd->Dispatch(blocks, 1, 1);
    }
    uav_barrier();
    cmd->SetPipelineState(s.cs_scan);
    cmd->Dispatch(1, 1, 1);
    uav_barrier();
    if (blocks) {
        cmd->SetPipelineState(s.cs_scatter);
        cmd->Dispatch(blocks, 1, 1);
    }
    // What the draws read of the cull's: the commands, the order as instance data, each row's
    // matrix and lights.
    rb_transition(cmd, s.indirect, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    rb_transition(cmd, s.order, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    rb_transition(cmd, s.matrices, kShaderRead);
    rb_transition(cmd, s.instance_lights, kShaderRead);
    rb_label_end(r, cmd);
}

// The meshes' and the sky's bindings.
void bind_world(Renderer* r, R3& s, FrameInFlight& f) {
    ID3D12GraphicsCommandList* cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    cmd->SetGraphicsRootSignature(s.mesh_root);
    cmd->SetGraphicsRootShaderResourceView(kMeshInstances, s.instances.gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshMaterials, s.materials.gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshMeshes, s.meshes.gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshGroups, s.groups.gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshMatrices, s.matrices.gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshView, s.views[fi].gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshLights, s.lights[fi].gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshInstanceLights, s.instance_lights.gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshPalette, s.palettes[fi].gpu());
    cmd->SetGraphicsRootShaderResourceView(kMeshSkin, s.qskin.gpu());
    cmd->SetGraphicsRootDescriptorTable(kMeshTextures, rb_heap_gpu(r, kHeapTextures + fi * kMaxTextures));
    D3D12_GPU_DESCRIPTOR_HANDLE samplers = r->sampler_heap->GetGPUDescriptorHandleForHeapStart();
    samplers.ptr += (UINT64)kSamplers2D * r->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    cmd->SetGraphicsRootDescriptorTable(kMeshSamplers, samplers);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void world_pass(Renderer* r, R3& s, FrameInFlight& f) {
    RenderWorld3& w = s.world;
    ID3D12GraphicsCommandList* cmd = f.cmd;
    rb_label_begin(r, cmd, "world3");
    bool ms = s.samples > 1;
    Image3& color = ms ? s.ms_target : s.target;
    Image3& depth = ms ? s.ms_depth : s.depth;
    image_to(cmd, color, D3D12_RESOURCE_STATE_RENDER_TARGET);
    image_to(cmd, depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_of(s, ms ? 1 : 0), dsv = dsv_of(s, ms ? 1 : 0);
    cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    const View3& v = w.view;
    const f32 clear[4] = {v.clear ? v.clear_color.r : 0.0f, v.clear ? v.clear_color.g : 0.0f, v.clear ? v.clear_color.b : 0.0f, v.clear ? v.clear_color.a : 0.0f};
    cmd->ClearRenderTargetView(rtv, clear, 0, nullptr);
    cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr); // reverse-Z: far
    D3D12_VIEWPORT vp{0.0f, 0.0f, (f32)s.width, (f32)s.height, 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, (LONG)s.width, (LONG)s.height};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &scissor);
    u32 draws = 0;
    bool bound = false;
    if (w.draw_order.len) {
        bind_world(r, s, f);
        bound = true;
        D3D12_INDEX_BUFFER_VIEW ib{s.indices.gpu(), (UINT)s.indices.size, DXGI_FORMAT_R32_UINT};
        cmd->IASetIndexBuffer(&ib);
        u32 format_bound = 99;
        for (u32 p = 0; p < kR3Pipelines; ++p) {
            if (!w.pipeline_count[p]) continue;
            u32 format = p >= 4 ? 1 : 0;
            if (format != format_bound) {
                const Buffer& vb = format ? s.qvertices : s.vertices;
                D3D12_VERTEX_BUFFER_VIEW views[2] = {{vb.gpu(), (UINT)vb.size, format ? (UINT)sizeof(Vertex3Q) : (UINT)sizeof(Vertex3)},
                                                     {s.order.gpu(), (UINT)s.order.size, sizeof(u32)}};
                cmd->IASetVertexBuffers(0, 2, views);
                format_bound = format;
            }
            cmd->SetPipelineState(s.pipes[p]);
            cmd->ExecuteIndirect(s.draw_signature, w.pipeline_count[p], s.indirect.resource, (u64)w.pipeline_first[p] * kDrawStride, nullptr, 0);
            ++draws;
        }
    }
    KV_COUNTER("3d indirect draws", draws);
    if (v.env.sky != Sky3::None) {
        if (!bound) bind_world(r, s, f);
        cmd->SetPipelineState(s.sky);
        cmd->DrawInstanced(3, 1, 0, 0);
    }
    if (ms) {
        // The samples' average into the target; their nearest depth (the maximum, reverse-Z)
        // into the depth, for debug3's lines to test against after the composite.
        image_to(cmd, s.ms_target, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        image_to(cmd, s.target, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        cmd->ResolveSubresource(s.target.resource, 0, s.ms_target.resource, 0, kWorldFormat);
        ID3D12GraphicsCommandList1* cmd1 = nullptr;
        if (SUCCEEDED(cmd->QueryInterface(IID_PPV_ARGS(&cmd1)))) {
            image_to(cmd, s.ms_depth, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            image_to(cmd, s.depth, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            cmd1->ResolveSubresourceRegion(s.depth.resource, 0, 0, 0, s.ms_depth.resource, 0, nullptr, kDepthFormat, D3D12_RESOLVE_MODE_MAX);
            cmd1->Release();
        } else {
            // No resolve of depth here (before Windows 10 1703): the depth stays far, and every
            // debug line shows through the world.
            if (!s.warned_depth) KV_WARN("d3d12", "no depth resolve on this system: under MSAA, debug lines are not hidden by the world");
            s.warned_depth = true;
            image_to(cmd, s.depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            cmd->ClearDepthStencilView(dsv_of(s, 0), D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
        }
    }
    image_to(cmd, s.target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    image_to(cmd, s.depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    rb_label_end(r, cmd);
}

#if KV_DEV
// The debug lines' root signature and pipeline, on first use.
bool fit_debug(Renderer* r, R3& s) {
    if (s.debug_pipe) return true;
    if (!s.debug_root) {
        static const char* const entries[2] = {"vs_debug", "fs_debug"};
        if (!rb_load_shader_entries(r, "debug3.dxil.zip", entries, s.debug_blobs, 2)) return false;
        D3D12_ROOT_PARAMETER1 p[kDebugRootCount]{};
        root_constants(p[kDebugPush], 4, D3D12_SHADER_VISIBILITY_ALL);
        root_view(p[kDebugLines], false, 0);
        root_view(p[kDebugView], false, 1);
        D3D12_DESCRIPTOR_RANGE1 depth{};
        depth.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        depth.NumDescriptors     = 1;
        depth.BaseShaderRegister = 2;
        root_table(p[kDebugDepth], &depth);
        D3D12_ROOT_SIGNATURE_DESC1 rs{};
        rs.NumParameters = kDebugRootCount;
        rs.pParameters   = p;
        if (!(s.debug_root = rb_make_root_signature(r, rs, "debug3"))) return false;
    }
    s.debug_pipe = make_graphics(r, s.debug_root, s.debug_blobs[0], s.debug_blobs[1], 0, false, kOutputFormat, blend_over(D3D12_BLEND_SRC_ALPHA), "debug3");
    return s.debug_pipe != nullptr;
}

// The lines debug3 handed over, after the composite, in the same pass. Then forgotten.
void debug_lines(Renderer* r, R3& s, FrameInFlight& f) {
    Array<DebugLine3>& lines = s.world.debug_lines;
    if (!lines.len) return;
    u32 fi = (u32)(&f - r->frames);
    u64 bytes = (u64)lines.len * sizeof(DebugLine3);
    if (!fit_debug(r, s)) { lines.clear(); return; }
    Buffer& lb = s.debug_lines[fi];
    if (lb.size < bytes) {
        if (lb.resource) rb_defer_destroy_buffer(r, lb);
        u64 want = bytes < 64 * 1024 ? 64 * 1024 : bytes * 2;
        if (!rb_create_buffer(r, D3D12_HEAP_TYPE_UPLOAD, want, false, lb, "debug3 lines")) { lines.clear(); return; }
    }
    memcpy(lb.mapped, lines.data, bytes);
    // The world's depth, in this frame's place in the heap (its fence has passed).
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format                  = kDepthRead;
    sd.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels     = 1;
    r->device->CreateShaderResourceView(s.depth.resource, &sd, rb_heap_cpu(r, kHeap3 + fi * 2 + 1));
    u32 ow = r->swapchain.width, oh = r->swapchain.height;
    struct { f32 w, h, scale, pad; } push{(f32)ow, (f32)oh, (f32)s.width / (f32)(ow ? ow : 1), 0.0f};
    ID3D12GraphicsCommandList* cmd = f.cmd;
    rb_label_begin(r, cmd, "debug3");
    cmd->SetGraphicsRootSignature(s.debug_root);
    cmd->SetPipelineState(s.debug_pipe);
    cmd->SetGraphicsRoot32BitConstants(kDebugPush, sizeof push / 4, &push, 0);
    cmd->SetGraphicsRootShaderResourceView(kDebugLines, lb.gpu());
    cmd->SetGraphicsRootShaderResourceView(kDebugView, s.views[fi].gpu());
    cmd->SetGraphicsRootDescriptorTable(kDebugDepth, rb_heap_gpu(r, kHeap3 + fi * 2 + 1));
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(6, lines.len, 0, 0);
    rb_label_end(r, cmd);
    lines.clear();
}
#endif

void composite(Renderer* r, R3& s, FrameInFlight& f) {
    ID3D12GraphicsCommandList* cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    // The world target, in this frame's place in the heap (its fence has passed).
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format                  = kWorldFormat;
    sd.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels     = 1;
    r->device->CreateShaderResourceView(s.target.resource, &sd, rb_heap_cpu(r, kHeap3 + fi * 2));
    struct { f32 exposure; u32 tonemap; f32 scale; u32 pad; } push{s.world.view.exposure, (u32)s.world.view.tonemap, 1.0f, 0};
    rb_label_begin(r, cmd, "composite3");
    D3D12_VIEWPORT vp{0.0f, 0.0f, (f32)r->swapchain.width, (f32)r->swapchain.height, 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, (LONG)r->swapchain.width, (LONG)r->swapchain.height};
    cmd->RSSetViewports(1, &vp);
    cmd->RSSetScissorRects(1, &scissor);
    cmd->SetGraphicsRootSignature(s.comp_root);
    cmd->SetPipelineState(s.composite);
    cmd->SetGraphicsRoot32BitConstants(kCompPush, sizeof push / 4, &push, 0);
    cmd->SetGraphicsRootDescriptorTable(kCompWorld, rb_heap_gpu(r, kHeap3 + fi * 2));
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(3, 1, 0, 0);
    rb_label_end(r, cmd);
    // The sprites' root signature and bindings are made again by the core (rb_bind_sprites)
    // before anything of theirs draws.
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
        if (!fit_samples(r, *s, s->world.view.samples) || !fit_targets(r, *s, f->width, f->height)) return false;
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
    if (!rw3_init(g_r3->world, r->general)) { KV_ERROR("d3d12", "the 3D world could not be made"); return nullptr; }
    g_r3->world.frames_in_flight = kFramesInFlight;
    return &g_r3->world;
}

} } // namespace kv::KV_RB_NS
