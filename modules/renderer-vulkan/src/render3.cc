// The Vulkan backend's 3D half (render3; docs/design/render3-seam.md). Compiled alone, out of
// the backend's unity file: nothing in the backend refers to it, so a program that does not
// link render3, which calls r3_world, links none of it.
//
// What it keeps: the 3D world (korvid/render/world3.h) and the GPU's copy of it, grown by
// doubling as the sprite tables are; the world target (RGBA16F) and its depth (D32F,
// reverse-Z), made at the window's size on the first frame with a view; the compute
// pipelines of the cull (cull3.spv), eight mesh pipelines (opaque and mask, one- and
// two-sided, for each vertex format: mesh3.spv), the sky (sky3.spv) and the composite
// (composite3.spv). The core's frame calls frame3 at
// its points (korvid/render/core/core.h, "the 3D pass"):
//
//   Begin      a frame of the world begins: the draw order made again if it must be; whether
//              a view draws, and its layer
//   Uploads    the rows that changed (instances, materials, meshes, groups, the draw order,
//              geometry), copied out of the frame ring
//   World      for each view in turn (3D slice 5): its view block and light table written;
//              the counts cleared; cull (which chooses each row's point lights), scan,
//              scatter; then a pass over its rectangle of the world target: the groups
//              drawn, multi-draw-indirect per pipeline, then the sky where nothing was, then
//              the blended list. When something reads the opaque's depth (soft particles),
//              the pass is two: the groups, then the depth made readable, then the rest. The
//              views share the cull's tables, so each waits for the one before's draws.
//   Composite  a triangle a view at the world layer asked for, scissored to its rectangle,
//              into the pass that draws that layer; then their debug lines
//   Destroy    everything above, the device idle
#include "renderer_internal.h"
#include "korvid/render/world3.h"
#include "korvid/core/memory.h"
#include <new>
#include <string.h>

namespace kv { namespace KV_RB_NS {

namespace {

constexpr VkFormat kWorldFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
// The world's depth (reverse-Z) and, beside it, a stencil (3D slice 5: the bit of what takes no
// decals): D32F with S8 where the device has it, else D32F alone, and every surface takes decals.
VkFormat           g_depth_format = VK_FORMAT_D32_SFLOAT;
bool               g_stencil = false;
VkImageAspectFlags g_depth_aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
constexpr u32      kBindings    = 28; // storage buffers: 0 to 11, 13 to 27 and 29; 12 is the samplers' array, 28 the depth
constexpr u32      kSamplerBinding = 12;
constexpr u32      kDepthBinding = 28;  // the opaque's depth, a sampled image (3D slice 5)
// A storage buffer's binding by its place among them: the last, the frame's decals (3D slice 5), is 29.
constexpr u32 binding_of(u32 i) { return i < kSamplerBinding ? i : i + 1 < kDepthBinding ? i + 1 : i + 2; }
constexpr u32      kDrawStride  = 5 * sizeof(u32); // VkDrawIndexedIndirectCommand

struct Image3 {
    VkImage        image  = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView    view   = VK_NULL_HANDLE; // every aspect: an attachment
    VkImageView    read   = VK_NULL_HANDLE; // a depth and stencil image's depth alone, for sampling; else `view`
};

struct R3 {
    RenderWorld3 world;
    bool ready = false, failed = false;

    // The tables, device-local; capacities in rows.
    Buffer instances, materials, meshes, groups, draw_order, counts, starts, ranks, order, matrices, indirect, vertices, indices, qvertices;
    Buffer instance_lights;        // uint4 a row: the cull's four point lights
    Buffer billboards;             // GpuBillboard3 a row, beside the instances (3D slice 5)
    u32    cap_instances = 0, cap_groups = 0, cap_draws = 0, cap_vertices = 0, cap_indices = 0, cap_qvertices = 0;
    VkSampler samplers[kR3Samplers] = {}; // the materials' (rw3_sampler_of), immutable in the set
    Buffer views[kFramesInFlight][kR3MaxViews]; // host-visible GpuView3, one a view
    Buffer lights[kFramesInFlight][kR3MaxViews]; // host-visible GpuLight3 table, kR3MaxLights rows, one a view (its mask)
    Buffer palettes[kFramesInFlight]; // host-visible joint matrices (3D slice 4), kR3MaxPalette rows of three float4
    Buffer qskin;                   // the skin stream beside the quantized vertices, a uint2 each
    // Blending (3D slice 5): the blended list, a view's (key, slot) pairs, the sorted rows and
    // their draws; the list's slots and the pairs' power of two.
    Buffer blended, blend_keys, blend_order, blend_draws;
    u32    cap_blended = 0, blend_size = 0;
    u64    blended_uploaded = ~0ull;    // the world's blended_version last uploaded
    // The frame's particles, their runs and their items (3D slice 5): host-visible, a set a
    // frame in flight, written whole each frame; capacities in rows, grown by doubling.
    Buffer particles[kFramesInFlight], particle_runs[kFramesInFlight], particle_items[kFramesInFlight];
    u32    cap_particles[kFramesInFlight] = {}, cap_runs[kFramesInFlight] = {}, cap_items[kFramesInFlight] = {};
    Buffer decals[kFramesInFlight]; // the frame's GpuDecal3 rows (3D slice 5), likewise
    u32    cap_decals[kFramesInFlight] = {};
    u32    generation = 1;          // moves when a table is replaced: each frame's set is written again
    u32    set_generation[kFramesInFlight][kR3MaxViews] = {};
    u32    set_depth[kFramesInFlight][kR3MaxViews] = {}; // the depth binding as written: 0 never, 1 the blank, else 2 + targets_made
    u32    targets_made = 0;        // moves when the targets are made again
    bool   upload_groups = true, upload_draws = true, upload_all_materials = true;

    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout      layout = VK_NULL_HANDLE;   // set 0 ours, set 1 the sprites' textures
    VkDescriptorPool      pool = VK_NULL_HANDLE;
    VkDescriptorSet       sets[kFramesInFlight][kR3MaxViews] = {}; // a view's tables: its view block and light table
    VkShaderModule        cull_shader = VK_NULL_HANDLE, mesh_shader = VK_NULL_HANDLE, composite_shader = VK_NULL_HANDLE, sky_shader = VK_NULL_HANDLE;
    VkShaderModule        blend_shader = VK_NULL_HANDLE;
    VkPipeline            sky = VK_NULL_HANDLE, blend = VK_NULL_HANDLE; // blend: every blended mesh, in the sorted order
    VkPipeline            decal_mul = VK_NULL_HANDLE, decal_alpha = VK_NULL_HANDLE; // the decals' two blends (3D slice 5)
    VkPipeline            cs_cull = VK_NULL_HANDLE, cs_scan = VK_NULL_HANDLE, cs_scatter = VK_NULL_HANDLE;
    VkPipeline            cs_blend_keys = VK_NULL_HANDLE, cs_blend_sort = VK_NULL_HANDLE, cs_blend_draws = VK_NULL_HANDLE;
    VkPipeline            pipes[kR3Pipelines] = {};

    // The composite: its own set (the world target) and push block.
    VkDescriptorSetLayout comp_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout      comp_layout = VK_NULL_HANDLE;
    VkDescriptorPool      comp_pool = VK_NULL_HANDLE;
    VkDescriptorSet       comp_sets[kFramesInFlight] = {};
    VkPipeline            composite = VK_NULL_HANDLE;
    VkFormat              composite_format = VK_FORMAT_UNDEFINED;

#if KV_DEV
    // Debug lines: their own set (the lines, the view, the world's depth) and push block.
    VkShaderModule        debug_shader = VK_NULL_HANDLE;
    VkDescriptorSetLayout debug_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout      debug_layout = VK_NULL_HANDLE;
    VkDescriptorPool      debug_pool = VK_NULL_HANDLE;
    VkDescriptorSet       debug_sets[kFramesInFlight][kR3MaxViews] = {};
    VkPipeline            debug_pipe = VK_NULL_HANDLE;
    VkFormat              debug_format = VK_FORMAT_UNDEFINED;
    Buffer                debug_lines[kFramesInFlight];
#endif

    Image3     target, depth;  // single-sampled: what the composite and debug3 read
    Image3     ms_target, ms_depth; // multisampled, resolved into the two above; none at 1 sample
    // A texel of depth the depth binding names when no view reads the opaque's (3D slice 5): the
    // blended fragment declares the binding, so it must name an image in the layout it is read in.
    Image3     blank_depth;
    bool       blank_ready = false; // in its layout
    bool       depth_read = false;  // this frame's passes are split around a read of the depth
    u32        samples = 1;     // the mesh and sky pipelines' and the multisampled images' count
    VkExtent2D extent{0, 0};
    bool       drawing = false; // this frame draws a view
    ViewPixels3 rects[kR3MaxViews] = {}; // this frame's views' rectangles in the target
    u32        warned_unorm = 0; // texture slots whose UNORM format was logged (a few)
};

R3* g_r3 = nullptr; // one renderer a process

// ---- resources ------------------------------------------------------------------------------

const VkBufferUsageFlags kTable = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

bool make_table(Renderer* r, Buffer& b, u64 bytes, VkBufferUsageFlags usage, const char* name) {
    if (b.buffer) rb_defer_destroy_buffer(r, b);
    if (!rb_create_device_buffer(r, bytes < 16 ? 16 : bytes, usage, b)) return false;
    rb_name(r, VK_OBJECT_TYPE_BUFFER, (u64)b.buffer, name);
    return true;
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
    if (w.instances.len > s.cap_instances || !s.instances.buffer) {
        s.cap_instances = grown(s.cap_instances, w.instances.len, 1024);
        u64 n = s.cap_instances;
        if (!make_table(r, s.instances, n * sizeof(GpuInstance3), kTable, "3d instances") ||
            !make_table(r, s.ranks, n * 4, kTable, "3d ranks") || !make_table(r, s.order, n * 4, kTable, "3d order") ||
            !make_table(r, s.matrices, n * 48, kTable, "3d matrices") || !make_table(r, s.instance_lights, n * 16, kTable, "3d instance lights") ||
            !make_table(r, s.billboards, n * sizeof(GpuBillboard3), kTable, "3d billboards"))
            return false;
        w.instance_dirty.resize_fill((s.cap_instances + 63) / 64, 0);
        for (u32 i = 0; i < (w.instances.len + 63) / 64; ++i) w.instance_dirty[i] = ~0ull;
        ++s.generation;
    }
    if (w.groups.len > s.cap_groups || !s.groups.buffer) {
        s.cap_groups = grown(s.cap_groups, w.groups.len, 256);
        u64 n = s.cap_groups;
        if (!make_table(r, s.groups, n * sizeof(GpuGroup3), kTable, "3d groups") ||
            !make_table(r, s.counts, n * 4, kTable, "3d counts") || !make_table(r, s.starts, n * 4, kTable, "3d starts"))
            return false;
        s.upload_groups = true;
        ++s.generation;
    }
    if (w.draw_order.len > s.cap_draws || !s.draw_order.buffer) {
        s.cap_draws = grown(s.cap_draws, w.draw_order.len, 256);
        u64 n = s.cap_draws;
        if (!make_table(r, s.draw_order, n * 4, kTable, "3d draw order") ||
            !make_table(r, s.indirect, n * kDrawStride, kTable | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, "3d draws"))
            return false;
        s.upload_draws = true;
        ++s.generation;
    }
    if (!s.materials.buffer) {
        if (!make_table(r, s.materials, (u64)kR3MaxMaterials * sizeof(GpuMaterial3), kTable, "3d materials") ||
            !make_table(r, s.meshes, (u64)kR3MaxMeshes * sizeof(GpuMesh3), kTable, "3d meshes"))
            return false;
        ++s.generation;
    }
    if (rw3_blend_items(w) > s.cap_blended || !s.blended.buffer) {
        s.cap_blended = grown(s.cap_blended, rw3_blend_items(w), 64);
        u64 n = s.cap_blended;
        if (!make_table(r, s.blended, n * 4, kTable, "3d blended") || !make_table(r, s.blend_keys, n * 8, kTable, "3d blend keys") ||
            !make_table(r, s.blend_order, n * 4, kTable, "3d blend order") ||
            !make_table(r, s.blend_draws, n * 16, kTable | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, "3d blend draws"))
            return false;
        s.blended_uploaded = ~0ull;
        ++s.generation;
    }
    if (w.vertices.len > s.cap_vertices || !s.vertices.buffer) {
        s.cap_vertices = grown(s.cap_vertices, w.vertices.len, 4096);
        if (!make_table(r, s.vertices, (u64)s.cap_vertices * sizeof(Vertex3), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | kTable, "3d vertices"))
            return false;
        ++s.generation; // the blended pipeline reads it as a table
        w.vertices_dirty_a = 0;
        w.vertices_dirty_b = w.vertices.len;
    }
    if (w.qvertices.len > s.cap_qvertices || !s.qvertices.buffer) {
        s.cap_qvertices = grown(s.cap_qvertices, w.qvertices.len, 4096);
        if (!make_table(r, s.qvertices, (u64)s.cap_qvertices * sizeof(Vertex3Q), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | kTable, "3d quantized vertices") ||
            !make_table(r, s.qskin, (u64)s.cap_qvertices * sizeof(SkinVertex3), kTable, "3d skin stream"))
            return false;
        ++s.generation; // the skin stream is in the set
        if (w.skinned_meshes) { w.qskin_dirty_a = 0; w.qskin_dirty_b = w.qskin.len; } // a new table: the skinned runs again
        w.qvertices_dirty_a = 0;
        w.qvertices_dirty_b = w.qvertices.len;
    }
    if (w.indices.len > s.cap_indices || !s.indices.buffer) {
        s.cap_indices = grown(s.cap_indices, w.indices.len, 8192);
        if (!make_table(r, s.indices, (u64)s.cap_indices * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | kTable, "3d indices"))
            return false;
        ++s.generation;
        w.indices_dirty_a = 0;
        w.indices_dirty_b = w.indices.len;
    }
    return true;
}

bool make_image(Renderer* r, Image3& img, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkExtent2D e, const char* name,
                u32 samples = 1) {
    VkImageCreateInfo ici{};
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = format;
    ici.extent        = {e.width, e.height, 1};
    ici.mipLevels     = 1;
    ici.arrayLayers   = 1;
    ici.samples       = (VkSampleCountFlagBits)samples;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = usage;
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_CHECK(vkCreateImage(r->device, &ici, nullptr, &img.image));
    rb_name(r, VK_OBJECT_TYPE_IMAGE, (u64)img.image, name);
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(r->device, img.image, &req);
    VkMemoryAllocateInfo mai{};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = req.size;
    mai.memoryTypeIndex = rb_find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX) { KV_ERROR("vulkan", "no device-local memory type"); return false; }
    VK_CHECK(vkAllocateMemory(r->device, &mai, nullptr, &img.memory));
    VK_CHECK(vkBindImageMemory(r->device, img.image, img.memory, 0));
    VkImageViewCreateInfo vci{};
    vci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image            = img.image;
    vci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vci.format           = format;
    vci.subresourceRange = {aspect, 0, 1, 0, 1};
    VK_CHECK(vkCreateImageView(r->device, &vci, nullptr, &img.view));
    img.read = img.view;
    if ((aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && (usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
        vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VK_CHECK(vkCreateImageView(r->device, &vci, nullptr, &img.read));
    }
    return true;
}

void retire_image(Renderer* r, Image3& img) {
    if (img.read != img.view) rb_defer_destroy(r, Garbage::ImageViewKind, (u64)img.read);
    rb_defer_destroy(r, Garbage::ImageViewKind, (u64)img.view);
    rb_defer_destroy(r, Garbage::ImageKind, (u64)img.image);
    rb_defer_destroy(r, Garbage::MemoryKind, (u64)img.memory);
    img = Image3{};
}

void destroy_image_now(Renderer* r, Image3& img) {
    if (img.read && img.read != img.view) vkDestroyImageView(r->device, img.read, nullptr);
    if (img.view) vkDestroyImageView(r->device, img.view, nullptr);
    if (img.image) vkDestroyImage(r->device, img.image, nullptr);
    if (img.memory) vkFreeMemory(r->device, img.memory, nullptr);
    img = Image3{};
}

// The targets for an output of this size and samples: made again when either moved.
bool fit_targets(Renderer* r, R3& s, u32 width, u32 height) {
    bool ms = s.samples > 1;
    if (s.target.image && s.extent.width == width && s.extent.height == height && (s.ms_target.image != VK_NULL_HANDLE) == ms) return true;
    if (s.target.image) { retire_image(r, s.target); retire_image(r, s.depth); }
    if (s.ms_target.image) { retire_image(r, s.ms_target); retire_image(r, s.ms_depth); }
    VkExtent2D e{width, height};
    if (!make_image(r, s.target, kWorldFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, e, "world3 target") ||
        !make_image(r, s.depth, g_depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, g_depth_aspect, e, "world3 depth"))
        return false;
    if (ms && (!make_image(r, s.ms_target, kWorldFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, e,
                           "world3 target (samples)", s.samples) ||
               !make_image(r, s.ms_depth, g_depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, g_depth_aspect, e,
                           "world3 depth (samples)", s.samples)))
        return false;
    s.extent = e;
    ++s.targets_made;
    KV_INFO("vulkan", "world3 target %ux%u, %u samples", width, height, s.samples);
    return true;
}

// ---- pipelines ------------------------------------------------------------------------------

// The materials' samplers: mag (nearest, linear) x min (nearest, linear from level 0,
// trilinear and anisotropic) x wrap s x wrap t (repeat, clamp, mirror), in rw3_sampler_of's order.
bool make_samplers(Renderer* r, R3& s) {
    const VkSamplerAddressMode wraps[3] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
    for (u32 mag = 0; mag < 2; ++mag)
        for (u32 min = 0; min < 3; ++min)
            for (u32 ws = 0; ws < 3; ++ws)
                for (u32 wt = 0; wt < 3; ++wt) {
                    VkSamplerCreateInfo sci{};
                    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
                    sci.magFilter = mag ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                    sci.minFilter = min ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                    sci.mipmapMode = min == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
                    sci.addressModeU = wraps[ws];
                    sci.addressModeV = wraps[wt];
                    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
                    sci.minLod = 0.0f;
                    sci.maxLod = min == 2 ? VK_LOD_CLAMP_NONE : 0.0f; // nearest and linear read level 0 alone
                    sci.anisotropyEnable = min == 2 && r->max_anisotropy > 1.0f ? VK_TRUE : VK_FALSE;
                    sci.maxAnisotropy = r->max_anisotropy > 1.0f ? r->max_anisotropy : 1.0f;
                    VK_CHECK(vkCreateSampler(r->device, &sci, nullptr, &s.samplers[((mag * 3 + min) * 3 + ws) * 3 + wt]));
                }
    return true;
}

bool make_layouts(Renderer* r, R3& s) {
    if (!make_samplers(r, s)) return false;
    VkDescriptorSetLayoutBinding b[kBindings + 2]{};
    for (u32 i = 0; i < kBindings; ++i) {
        b[i].binding = binding_of(i);
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    b[kBindings].binding = kSamplerBinding;
    b[kBindings].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    b[kBindings].descriptorCount = kR3Samplers;
    b[kBindings].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b[kBindings].pImmutableSamplers = s.samplers;
    b[kBindings + 1].binding = kDepthBinding;
    b[kBindings + 1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    b[kBindings + 1].descriptorCount = 1;
    b[kBindings + 1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci.bindingCount = kBindings + 2;
    lci.pBindings = b;
    VK_CHECK(vkCreateDescriptorSetLayout(r->device, &lci, nullptr, &s.set_layout));
    VkDescriptorSetLayout sets[2] = {s.set_layout, r->textures_layout};
    VkPushConstantRange blend_push{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32}; // blend3.slang's BlendPush
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 2;
    plci.pSetLayouts = sets;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &blend_push;
    VK_CHECK(vkCreatePipelineLayout(r->device, &plci, nullptr, &s.layout));
    constexpr u32 kSets = kFramesInFlight * kR3MaxViews;
    VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindings * kSets}, {VK_DESCRIPTOR_TYPE_SAMPLER, kR3Samplers * kSets},
                                     {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets}};
    VkDescriptorPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pci.maxSets = kSets;
    pci.poolSizeCount = 3;
    pci.pPoolSizes = sizes;
    VK_CHECK(vkCreateDescriptorPool(r->device, &pci, nullptr, &s.pool));
    VkDescriptorSetLayout ls[kSets];
    for (u32 i = 0; i < kSets; ++i) ls[i] = s.set_layout;
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = s.pool;
    ai.descriptorSetCount = kSets;
    ai.pSetLayouts = ls;
    VK_CHECK(vkAllocateDescriptorSets(r->device, &ai, &s.sets[0][0]));

    // The composite's: the world target, read by Load (no sampler), and a push block.
    VkDescriptorSetLayoutBinding cb{};
    cb.binding = 0;
    cb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    cb.descriptorCount = 1;
    cb.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    lci.bindingCount = 1;
    lci.pBindings = &cb;
    VK_CHECK(vkCreateDescriptorSetLayout(r->device, &lci, nullptr, &s.comp_set_layout));
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &s.comp_set_layout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    VK_CHECK(vkCreatePipelineLayout(r->device, &plci, nullptr, &s.comp_layout));
    VkDescriptorPoolSize csize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kFramesInFlight};
    pci.poolSizeCount = 1;
    pci.pPoolSizes = &csize;
    VK_CHECK(vkCreateDescriptorPool(r->device, &pci, nullptr, &s.comp_pool));
    for (u32 i = 0; i < kFramesInFlight; ++i) ls[i] = s.comp_set_layout;
    ai.descriptorPool = s.comp_pool;
    ai.descriptorSetCount = kFramesInFlight;
    VK_CHECK(vkAllocateDescriptorSets(r->device, &ai, s.comp_sets));
    return true;
}

bool make_compute(Renderer* r, R3& s, const char* entry, VkPipeline* out, VkShaderModule module = VK_NULL_HANDLE) {
    VkComputePipelineCreateInfo ci{};
    ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module ? module : s.cull_shader;
    ci.stage.pName  = entry;
    ci.layout       = s.layout;
    VK_CHECK(vkCreateComputePipelines(r->device, VK_NULL_HANDLE, 1, &ci, nullptr, out));
    rb_name(r, VK_OBJECT_TYPE_PIPELINE, (u64)*out, entry);
    return true;
}

// A graphics pipeline: two stages, a vertex layout or none, a depth attachment or none.
// mesh: 0 none (a full-screen triangle, the lines), 1 Vertex3, 2 Vertex3Q.
// sky: no vertex layout, tested for equality with the cleared depth and not written.
// stencil (3D slice 5): kStencilWrite writes the reference (dynamic) into bit 0, what takes no
// decals; kStencilDecal tests that bit for 0, with the depth attached but neither tested nor
// written, and draws a box's back faces.
enum : u32 { kStencilNone = 0, kStencilWrite = 1, kStencilDecal = 2 };
VkPipeline make_graphics(Renderer* r, VkPipelineLayout layout, VkShaderModule vm, const char* vs, VkShaderModule fm, const char* fs,
                         u32 mesh, bool cull, VkFormat color_format, const VkPipelineColorBlendAttachmentState& attachment, const char* label,
                         bool sky = false, u32 samples = 1, bool blended = false, u32 stencil = kStencilNone) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vm;
    stages[0].pName  = vs;
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fm;
    stages[1].pName  = fs;
    VkVertexInputBindingDescription vb{0, mesh == 2 ? (u32)sizeof(Vertex3Q) : (u32)sizeof(Vertex3), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va[4] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, 24},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
    };
    VkVertexInputAttributeDescription vq[6] = {
        {0, 0, VK_FORMAT_R16G16B16A16_UNORM, 0},
        {1, 0, VK_FORMAT_R16G16_SNORM, 8},
        {2, 0, VK_FORMAT_R16G16_SNORM, 12},
        {3, 0, VK_FORMAT_R16G16_SFLOAT, 16},
        {4, 0, VK_FORMAT_R16G16_SFLOAT, 20},
        {5, 0, VK_FORMAT_R8G8B8A8_UNORM, 24},
    };
    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (mesh) {
        vertex_input.vertexBindingDescriptionCount = 1;
        vertex_input.pVertexBindingDescriptions = &vb;
        vertex_input.vertexAttributeDescriptionCount = mesh == 2 ? 6 : 4;
        vertex_input.pVertexAttributeDescriptions = mesh == 2 ? vq : va;
    }
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount  = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode    = stencil == kStencilDecal ? VK_CULL_MODE_FRONT_BIT : cull ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    raster.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE; // the projection's y flip keeps a front face counter-clockwise in Vulkan's framebuffer
    raster.lineWidth   = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = (VkSampleCountFlagBits)samples;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    // blended: tested against the opaque, writing nothing.
    depth.depthTestEnable  = mesh || sky || blended ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = mesh && !blended ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp   = sky ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_GREATER; // reverse-Z: nearer is greater
    bool stenciled = stencil != kStencilNone && g_stencil;
    if (stenciled) {
        VkStencilOpState op{};
        op.failOp      = VK_STENCIL_OP_KEEP;
        op.depthFailOp = VK_STENCIL_OP_KEEP;
        op.passOp      = stencil == kStencilWrite ? VK_STENCIL_OP_REPLACE : VK_STENCIL_OP_KEEP;
        op.compareOp   = stencil == kStencilWrite ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_EQUAL;
        op.compareMask = 1;
        op.writeMask   = stencil == kStencilWrite ? 1 : 0;
        op.reference   = 0;
        depth.stencilTestEnable = VK_TRUE;
        depth.front = depth.back = op;
    }
    VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dynamic_state{};
    dynamic_state.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic_state.dynamicStateCount = stenciled && stencil == kStencilWrite ? 3u : 2u;
    dynamic_state.pDynamicStates    = dynamic;
    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount    = 1;
    rendering.pColorAttachmentFormats = &color_format;
    bool attached = mesh || sky || blended || stencil != kStencilNone;
    rendering.depthAttachmentFormat   = attached ? g_depth_format : VK_FORMAT_UNDEFINED;
    rendering.stencilAttachmentFormat = attached && g_stencil ? g_depth_format : VK_FORMAT_UNDEFINED;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments    = &attachment;
    VkGraphicsPipelineCreateInfo ci{};
    ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.pNext               = &rendering;
    ci.stageCount          = 2;
    ci.pStages             = stages;
    ci.pVertexInputState   = &vertex_input;
    ci.pInputAssemblyState = &assembly;
    ci.pViewportState      = &viewport;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState   = &multisample;
    ci.pDepthStencilState  = &depth;
    ci.pColorBlendState    = &blend;
    ci.pDynamicState       = &dynamic_state;
    ci.layout              = layout;
    VkPipeline out = VK_NULL_HANDLE;
    VkResult res = vkCreateGraphicsPipelines(r->device, VK_NULL_HANDLE, 1, &ci, nullptr, &out);
    if (res != VK_SUCCESS) { KV_ERROR("vulkan", "pipeline %s: %s", label, vk_result_name(res)); return VK_NULL_HANDLE; }
    rb_name(r, VK_OBJECT_TYPE_PIPELINE, (u64)out, label);
    return out;
}

// The pipelines that draw into the world target, at its samples.
bool make_world_pipelines(Renderer* r, R3& s) {
    VkPipelineColorBlendAttachmentState none{};
    none.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    static const char* const names[kR3Pipelines] = {"mesh3 opaque", "mesh3 opaque two-sided", "mesh3 mask", "mesh3 mask two-sided",
                                                    "mesh3q opaque", "mesh3q opaque two-sided", "mesh3q mask", "mesh3q mask two-sided"};
    for (u32 p = 0; p < kR3Pipelines; ++p) {
        bool q = p >= 4;
        s.pipes[p] = make_graphics(r, s.layout, s.mesh_shader, q ? "vs_mesh_q" : "vs_mesh", s.mesh_shader, (p & 2) ? "fs_mask" : "fs_opaque", q ? 2 : 1,
                                   (p & 1) == 0, kWorldFormat, none, names[p], false, s.samples, false, kStencilWrite);
        if (!s.pipes[p]) return false;
    }
    s.sky = make_graphics(r, s.layout, s.sky_shader, "vs_sky", s.sky_shader, "fs_sky", 0, false, kWorldFormat, none, "sky3", true, s.samples);
    // Blended (3D slice 5): premultiplied, one over one minus alpha, no vertex input, no culling.
    VkPipelineColorBlendAttachmentState pre{};
    pre.colorWriteMask      = none.colorWriteMask;
    pre.blendEnable         = VK_TRUE;
    pre.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    pre.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    pre.colorBlendOp        = VK_BLEND_OP_ADD;
    pre.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    pre.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    pre.alphaBlendOp        = VK_BLEND_OP_ADD;
    s.blend = make_graphics(r, s.layout, s.mesh_shader, "vs_blend", s.mesh_shader, "fs_blend", 0, false, kWorldFormat, pre, "mesh3 blend", false, s.samples, true);
    // Decals (3D slice 5): a multiply, the color times the decal's and the alpha kept; and an
    // alpha, premultiplied over, the alpha kept. Neither writes the target's alpha.
    VkPipelineColorBlendAttachmentState mul = pre;
    mul.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
    mul.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    mul.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    mul.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    VkPipelineColorBlendAttachmentState over = pre;
    over.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    over.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    s.decal_mul = make_graphics(r, s.layout, s.mesh_shader, "vs_decal", s.mesh_shader, "fs_decal", 0, false, kWorldFormat, mul, "decal3 multiply", false,
                                s.samples, false, kStencilDecal);
    s.decal_alpha = make_graphics(r, s.layout, s.mesh_shader, "vs_decal", s.mesh_shader, "fs_decal", 0, false, kWorldFormat, over, "decal3 alpha", false,
                                  s.samples, false, kStencilDecal);
    return s.sky != VK_NULL_HANDLE && s.blend != VK_NULL_HANDLE && s.decal_mul != VK_NULL_HANDLE && s.decal_alpha != VK_NULL_HANDLE;
}

bool make_pipelines(Renderer* r, R3& s) {
    if (!rb_load_shader(r, "cull3.spv", &s.cull_shader) || !rb_load_shader(r, "mesh3.spv", &s.mesh_shader) ||
        !rb_load_shader(r, "composite3.spv", &s.composite_shader) || !rb_load_shader(r, "sky3.spv", &s.sky_shader) ||
        !rb_load_shader(r, "blend3.spv", &s.blend_shader))
        return false;
    if (!make_compute(r, s, "cs_cull", &s.cs_cull) || !make_compute(r, s, "cs_scan", &s.cs_scan) || !make_compute(r, s, "cs_scatter", &s.cs_scatter) ||
        !make_compute(r, s, "cs_blend_keys", &s.cs_blend_keys, s.blend_shader) || !make_compute(r, s, "cs_blend_sort", &s.cs_blend_sort, s.blend_shader) ||
        !make_compute(r, s, "cs_blend_draws", &s.cs_blend_draws, s.blend_shader))
        return false;
    return make_world_pipelines(r, s);
}

// The samples a view asks for, as the device has them: the most it takes at or below.
u32 samples_for(const Renderer* r, u32 asked) {
    u32 n = asked >= 8 ? 8 : asked >= 4 ? 4 : asked >= 2 ? 2 : 1;
    u32 counts = r->msaa_counts & (g_stencil ? r->stencil_counts : ~0u);
    while (n > 1 && !(counts & n)) n /= 2;
    return n;
}

// The world pipelines and targets at the view's samples: made again when they move.
bool fit_samples(Renderer* r, R3& s, u32 asked) {
    u32 n = samples_for(r, asked);
    if (n == s.samples) return true;
    for (VkPipeline& p : s.pipes) { if (p) rb_defer_destroy(r, Garbage::PipelineKind, (u64)p); p = VK_NULL_HANDLE; }
    if (s.sky) rb_defer_destroy(r, Garbage::PipelineKind, (u64)s.sky);
    if (s.blend) rb_defer_destroy(r, Garbage::PipelineKind, (u64)s.blend);
    if (s.decal_mul) rb_defer_destroy(r, Garbage::PipelineKind, (u64)s.decal_mul);
    if (s.decal_alpha) rb_defer_destroy(r, Garbage::PipelineKind, (u64)s.decal_alpha);
    s.sky = s.blend = s.decal_mul = s.decal_alpha = VK_NULL_HANDLE;
    s.samples = n;
    return make_world_pipelines(r, s);
}

// The composite draws into the swapchain's format (the post target has the same).
bool fit_composite(Renderer* r, R3& s) {
    if (s.composite && s.composite_format == r->swapchain.format) return true;
    if (s.composite) rb_defer_destroy(r, Garbage::PipelineKind, (u64)s.composite);
    VkPipelineColorBlendAttachmentState pre{};
    pre.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    pre.blendEnable         = VK_TRUE;
    pre.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    pre.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    pre.colorBlendOp        = VK_BLEND_OP_ADD;
    pre.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    pre.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    pre.alphaBlendOp        = VK_BLEND_OP_ADD;
    s.composite = make_graphics(r, s.comp_layout, s.composite_shader, "vs_composite", s.composite_shader, "fs_composite", 0, false,
                                r->swapchain.format, pre, "composite3");
    s.composite_format = r->swapchain.format;
    return s.composite != VK_NULL_HANDLE;
}

// The depth's format (3D slice 5): D32F with S8 where the device draws into it and samples it,
// else D32F alone, logged once: then nothing is kept from decals.
void choose_depth(Renderer* r) {
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(r->gpu, VK_FORMAT_D32_SFLOAT_S8_UINT, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    g_stencil = (fp.optimalTilingFeatures & need) == need;
    g_depth_format = g_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D32_SFLOAT;
    g_depth_aspect = g_stencil ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    if (!g_stencil) KV_WARN("vulkan", "no D32_SFLOAT_S8_UINT depth: every surface takes decals (Mesh3's decals is not kept)");
}

// The depth's resolve under MSAA, and the stencil's beside it: the stencil goes unresolved
// where the device lets it, else both take the first sample.
VkResolveModeFlagBits depth_resolve(const Renderer* r) {
    return r->depth_resolve_max && (!g_stencil || r->stencil_resolve_none) ? VK_RESOLVE_MODE_MAX_BIT : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
}
VkRenderingAttachmentInfo stencil_of(const Renderer* r, const VkRenderingAttachmentInfo& depth) {
    VkRenderingAttachmentInfo st = depth;
    if (depth.resolveMode != VK_RESOLVE_MODE_NONE && r->stencil_resolve_none) {
        st.resolveMode = VK_RESOLVE_MODE_NONE;
        st.resolveImageView = VK_NULL_HANDLE;
    }
    return st;
}

bool make_ready(Renderer* r, R3& s) {
    if (s.ready || s.failed) return s.ready;
    s.failed = true;
    choose_depth(r);
    if (!make_layouts(r, s) || !make_pipelines(r, s)) { KV_ERROR("vulkan", "the 3D path could not be made: no 3D view is drawn"); return false; }
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        if (!rb_create_host_buffer(r, (u64)kR3MaxPalette * 48, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, s.palettes[i])) return false;
        rb_name(r, VK_OBJECT_TYPE_BUFFER, (u64)s.palettes[i].buffer, "3d palette");
        for (u32 v = 0; v < kR3MaxViews; ++v) {
            if (!rb_create_host_buffer(r, sizeof(GpuView3), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, s.views[i][v]) ||
                !rb_create_host_buffer(r, (u64)kR3MaxLights * sizeof(GpuLight3), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, s.lights[i][v]))
                return false;
            rb_name(r, VK_OBJECT_TYPE_BUFFER, (u64)s.views[i][v].buffer, "3d view");
            rb_name(r, VK_OBJECT_TYPE_BUFFER, (u64)s.lights[i][v].buffer, "3d lights");
        }
    }
    // An attachment's usage too: the combined read-only layout asks for it.
    if (!make_image(r, s.blank_depth, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VkExtent2D{1, 1}, "world3 blank depth")) return false;
    s.failed = false;
    s.ready = true;
    return true;
}

void destroy_now(Renderer* r, R3& s) {
    if (!r->device) return;
    Buffer* bufs[] = {&s.instances, &s.materials, &s.meshes, &s.groups, &s.draw_order, &s.counts, &s.starts, &s.ranks, &s.order,
                      &s.matrices, &s.indirect, &s.vertices, &s.indices, &s.qvertices, &s.instance_lights, &s.qskin,
                      &s.blended, &s.blend_keys, &s.blend_order, &s.blend_draws, &s.billboards};
    for (Buffer* b : bufs) rb_destroy_buffer(r, *b);
    for (auto& per : s.views) for (Buffer& b : per) rb_destroy_buffer(r, b);
    for (auto& per : s.lights) for (Buffer& b : per) rb_destroy_buffer(r, b);
    for (Buffer& b : s.palettes) rb_destroy_buffer(r, b);
    for (u32 i = 0; i < kFramesInFlight; ++i) { rb_destroy_buffer(r, s.particles[i]); rb_destroy_buffer(r, s.particle_runs[i]); rb_destroy_buffer(r, s.particle_items[i]); rb_destroy_buffer(r, s.decals[i]); }
    destroy_image_now(r, s.target);
    destroy_image_now(r, s.depth);
    destroy_image_now(r, s.ms_target);
    destroy_image_now(r, s.ms_depth);
    destroy_image_now(r, s.blank_depth);
    VkPipeline pipes[] = {s.cs_cull, s.cs_scan, s.cs_scatter, s.composite, s.sky, s.blend, s.cs_blend_keys, s.cs_blend_sort, s.cs_blend_draws,
                          s.decal_mul, s.decal_alpha};
    for (VkPipeline p : pipes) if (p) vkDestroyPipeline(r->device, p, nullptr);
    for (VkPipeline p : s.pipes) if (p) vkDestroyPipeline(r->device, p, nullptr);
    for (VkSampler& sm : s.samplers) if (sm) vkDestroySampler(r->device, sm, nullptr);
    VkShaderModule mods[] = {s.cull_shader, s.mesh_shader, s.composite_shader, s.sky_shader, s.blend_shader};
    for (VkShaderModule m : mods) if (m) vkDestroyShaderModule(r->device, m, nullptr);
    if (s.pool) vkDestroyDescriptorPool(r->device, s.pool, nullptr);
    if (s.comp_pool) vkDestroyDescriptorPool(r->device, s.comp_pool, nullptr);
    if (s.layout) vkDestroyPipelineLayout(r->device, s.layout, nullptr);
    if (s.comp_layout) vkDestroyPipelineLayout(r->device, s.comp_layout, nullptr);
    if (s.set_layout) vkDestroyDescriptorSetLayout(r->device, s.set_layout, nullptr);
    if (s.comp_set_layout) vkDestroyDescriptorSetLayout(r->device, s.comp_set_layout, nullptr);
#if KV_DEV
    for (Buffer& b : s.debug_lines) rb_destroy_buffer(r, b);
    if (s.debug_pipe) vkDestroyPipeline(r->device, s.debug_pipe, nullptr);
    if (s.debug_shader) vkDestroyShaderModule(r->device, s.debug_shader, nullptr);
    if (s.debug_pool) vkDestroyDescriptorPool(r->device, s.debug_pool, nullptr);
    if (s.debug_layout) vkDestroyPipelineLayout(r->device, s.debug_layout, nullptr);
    if (s.debug_set_layout) vkDestroyDescriptorSetLayout(r->device, s.debug_set_layout, nullptr);
#endif
}

// ---- the frame ------------------------------------------------------------------------------

void barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkMemoryBarrier2 mb{};
    mb.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask  = src_stage;
    mb.srcAccessMask = src_access;
    mb.dstStageMask  = dst_stage;
    mb.dstAccessMask = dst_access;
    VkDependencyInfo dep{};
    dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers    = &mb;
    vkCmdPipelineBarrier2(cmd, &dep);
}

void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                   VkImageLayout from, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access, VkImageLayout to) {
    VkImageMemoryBarrier2 b{};
    b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.srcStageMask        = src_stage;
    b.srcAccessMask       = src_access;
    b.dstStageMask        = dst_stage;
    b.dstAccessMask       = dst_access;
    b.oldLayout           = from;
    b.newLayout           = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image               = image;
    b.subresourceRange    = {aspect, 0, 1, 0, 1};
    VkDependencyInfo dep{};
    dep.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

// The frame's set, written again when a table was replaced since it last was (its fence has
// passed: the core records after the wait).
void write_sets(Renderer* r, R3& s, u32 fi, u32 vi) {
    // The depth binding: the opaque's when the passes are split around it, else the blank.
    u32 depth_key = s.depth_read ? 2 + s.targets_made : 1;
    if (s.set_depth[fi][vi] != depth_key) {
        VkDescriptorImageInfo di{};
        di.imageView = s.depth_read ? s.depth.read : s.blank_depth.view;
        di.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet dw{};
        dw.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        dw.dstSet = s.sets[fi][vi];
        dw.dstBinding = kDepthBinding;
        dw.descriptorCount = 1;
        dw.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        dw.pImageInfo = &di;
        vkUpdateDescriptorSets(r->device, 1, &dw, 0, nullptr);
        s.set_depth[fi][vi] = depth_key;
    }
    if (s.set_generation[fi][vi] == s.generation) return;
    const Buffer* tables[kBindings] = {&s.instances, &s.materials, &s.meshes, &s.groups, &s.draw_order, &s.counts, &s.starts,
                                      &s.ranks, &s.order, &s.matrices, &s.indirect, &s.views[fi][vi], &s.lights[fi][vi], &s.instance_lights,
                                      &s.palettes[fi], &s.qskin, &s.blended, &s.blend_keys, &s.blend_order, &s.blend_draws,
                                      &s.indices, &s.vertices, &s.qvertices, &s.billboards,
                                      &s.particles[fi], &s.particle_runs[fi], &s.particle_items[fi], &s.decals[fi]};
    VkDescriptorBufferInfo info[kBindings];
    VkWriteDescriptorSet w[kBindings]{};
    for (u32 i = 0; i < kBindings; ++i) {
        info[i] = VkDescriptorBufferInfo{tables[i]->buffer, 0, VK_WHOLE_SIZE};
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = s.sets[fi][vi];
        w[i].dstBinding = binding_of(i);
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[i].pBufferInfo = &info[i];
    }
    vkUpdateDescriptorSets(r->device, kBindings, w, 0, nullptr);
    s.set_generation[fi][vi] = s.generation;
}

// Stages `bytes` from `src` into `dst` at `offset` through the frame ring. False when the
// ring could not hold it.
bool copy_in(Renderer* r, FrameInFlight& f, Buffer& dst, u64 offset, const void* src, u64 bytes) {
    if (!bytes) return true;
    RingSpan span = rc_ring_alloc(r, bytes, 16);
    if (!span.ptr) return false;
    memcpy(span.ptr, src, bytes);
    VkBufferCopy region{span.offset, offset, bytes};
    vkCmdCopyBuffer(f.cmd, span.buffer.buffer, dst.buffer, 1, &region);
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
            KV_WARN("vulkan", "texture '%s' is in a color slot but RGBA8_UNORM: read as it is, not decoded from sRGB", name_str(r->textures.items[slot].name));
        }
    }
}

void uploads(Renderer* r, R3& s, FrameInFlight& f) {
    RenderWorld3& w = s.world;
    VkCommandBuffer cmd = f.cmd;
    // Whatever the last frame read these with is done before they are written.
    barrier(cmd, VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
            0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    bool ok = true;
    u32 rows = rw_dirty_runs(w.instance_dirty, w.instances.len, 32, [&](u32 a, u32 b) {
        u64 bytes = (u64)(b - a) * sizeof(GpuInstance3);
        RingSpan span = rc_ring_alloc(r, bytes, 16);
        if (!span.ptr) { ok = false; return; }
        rw3_stage_instances(w, a, b, (GpuInstance3*)span.ptr);
        VkBufferCopy region{span.offset, (u64)a * sizeof(GpuInstance3), bytes};
        vkCmdCopyBuffer(cmd, span.buffer.buffer, s.instances.buffer, 1, &region);
        // The billboards' rows beside them, the same run (zero for what is not one), once the
        // world has any: until then the uploads are what they were before billboards.
        if (!w.has_billboards) return;
        u64 bb = (u64)(b - a) * sizeof(GpuBillboard3);
        RingSpan bspan = rc_ring_alloc(r, bb, 16);
        if (!bspan.ptr) { ok = false; return; }
        rw3_stage_billboards(w, a, b, (GpuBillboard3*)bspan.ptr);
        VkBufferCopy bregion{bspan.offset, (u64)a * sizeof(GpuBillboard3), bb};
        vkCmdCopyBuffer(cmd, bspan.buffer.buffer, s.billboards.buffer, 1, &bregion);
    });
    w.rows_uploaded += rows;
    KV_COUNTER("3d rows uploaded", rows);
    if (s.upload_all_materials) {
        for (u32 i = 0; i < w.materials.len; ++i) { u32 word = i / 64; if (word >= w.material_dirty.len) w.material_dirty.resize_fill(word + 1, 0); w.material_dirty[word] |= 1ull << (i % 64); }
        s.upload_all_materials = false;
    }
    rw_dirty_runs(w.material_dirty, w.materials.len, 8, [&](u32 a, u32 b) {
        u64 bytes = (u64)(b - a) * sizeof(GpuMaterial3);
        RingSpan span = rc_ring_alloc(r, bytes, 16);
        if (!span.ptr) { ok = false; return; }
        GpuMaterial3* dst = (GpuMaterial3*)span.ptr;
        for (u32 i = a; i < b; ++i) {
            u32 slots[kR3Maps] = {};
            if (w.materials.is_alive(i)) material_slots(r, s, w.materials.items[i].desc, slots);
            rw3_material_row(w, i, slots, dst[i - a]);
        }
        VkBufferCopy region{span.offset, (u64)a * sizeof(GpuMaterial3), bytes};
        vkCmdCopyBuffer(cmd, span.buffer.buffer, s.materials.buffer, 1, &region);
    });
    rw_dirty_runs(w.mesh_dirty, w.meshes.len, 8, [&](u32 a, u32 b) {
        u64 bytes = (u64)(b - a) * sizeof(GpuMesh3);
        RingSpan span = rc_ring_alloc(r, bytes, 16);
        if (!span.ptr) { ok = false; return; }
        for (u32 i = a; i < b; ++i) rw3_mesh_row(w, i, ((GpuMesh3*)span.ptr)[i - a]);
        VkBufferCopy region{span.offset, (u64)a * sizeof(GpuMesh3), bytes};
        vkCmdCopyBuffer(cmd, span.buffer.buffer, s.meshes.buffer, 1, &region);
    });
    if (w.groups_dirty || s.upload_groups) {
        u64 bytes = (u64)w.groups.len * sizeof(GpuGroup3);
        RingSpan span = bytes ? rc_ring_alloc(r, bytes, 16) : RingSpan{};
        if (bytes && !span.ptr) ok = false;
        else if (bytes) {
            for (u32 g = 0; g < w.groups.len; ++g) rw3_group_row(w, g, ((GpuGroup3*)span.ptr)[g]);
            VkBufferCopy region{span.offset, 0, bytes};
            vkCmdCopyBuffer(cmd, span.buffer.buffer, s.groups.buffer, 1, &region);
        }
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
    if (!ok) KV_ERROR("vulkan", "the frame ring could not hold the 3D uploads: some rows are a frame late");
    barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT,
            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT);
}

// A host-visible table of this frame's, grown (by doubling, from `least` rows) to hold `n` rows of
// `row` bytes: a new one moves the sets' generation. False when it could not be made.
bool fit_host(Renderer* r, R3& s, Buffer& b, u32& cap, u32 n, u32 row, u32 least, const char* name) {
    if (b.buffer && n <= cap) return true;
    u32 c = grown(cap, n ? n : 1, least);
    if (b.buffer) rb_defer_destroy_buffer(r, b);
    if (!rb_create_host_buffer(r, (u64)c * row, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, b)) { cap = 0; return false; }
    rb_name(r, VK_OBJECT_TYPE_BUFFER, (u64)b.buffer, name);
    cap = c;
    ++s.generation;
    return true;
}

// The frame's particles, runs and items into this frame's tables (3D slice 5), before any view's
// set is written. False when a table could not be made: then no particle is drawn.
bool write_particles(Renderer* r, R3& s, u32 fi) {
    RenderWorld3& w = s.world;
    if (!fit_host(r, s, s.particles[fi], s.cap_particles[fi], w.particles.len, sizeof(Particle3), 1024, "3d particles") ||
        !fit_host(r, s, s.particle_runs[fi], s.cap_runs[fi], w.particle_runs.len, sizeof(GpuParticleRun3), 64, "3d particle runs") ||
        !fit_host(r, s, s.particle_items[fi], s.cap_items[fi], w.particle_items.len, 4, 1024, "3d particle items"))
        return false;
    memcpy(s.particles[fi].mapped, w.particles.data, (usize)w.particles.len * sizeof(Particle3));
    memcpy(s.particle_runs[fi].mapped, w.particle_runs.data, (usize)w.particle_runs.len * sizeof(GpuParticleRun3));
    memcpy(s.particle_items[fi].mapped, w.particle_items.data, (usize)w.particle_items.len * 4);
    return true;
}

// The frame's decals into this frame's table (3D slice 5). False when it could not be made:
// then no decal is drawn.
bool write_decals(Renderer* r, R3& s, u32 fi) {
    RenderWorld3& w = s.world;
    if (!fit_host(r, s, s.decals[fi], s.cap_decals[fi], w.decals.len, sizeof(GpuDecal3), 64, "3d decals")) return false;
    memcpy(s.decals[fi].mapped, w.decals.data, (usize)w.decals.len * sizeof(GpuDecal3));
    return true;
}

// View `vi`'s cull: its view block and light table written, the counts cleared, then cull,
// scan and scatter into the tables its draws read.
void compute(Renderer* r, R3& s, FrameInFlight& f, const RenderView& view, u32 vi) {
    RenderWorld3& w = s.world;
    const View3& v = w.views[vi];
    VkCommandBuffer cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    u32 lights = rw3_light_table(w, v, view.alpha, (GpuLight3*)s.lights[fi][vi].mapped, kR3MaxLights);
    const ViewPixels3& px = s.rects[vi];
    GpuView3 block;
    rw3_view_block(w, v, (f32)(px.x1 - px.x0) / (f32)(px.y1 - px.y0), view.alpha, lights, block);
    block.forward[3] = (f32)s.samples;
    block.view_index = vi;
    // The particle runs' lights for this view (3D slice 5), into this frame's run table.
    if (w.particle_runs.len) rw3_particle_lights(w, vi, (const GpuLight3*)s.lights[fi][vi].mapped, lights, (GpuParticleRun3*)s.particle_runs[fi].mapped);
    if (v.env.sky == Sky3::Cubemap)
        for (u32 k = 0; k < 6; ++k) block.sky_slots[k] = v.env.sky_faces[k].is_null() ? 0 : renderer_texture_slot(r, v.env.sky_faces[k]);
    memcpy(s.views[fi][vi].mapped, &block, sizeof block);
    write_sets(r, s, fi, vi);

    rb_label_begin(r, cmd, "cull3");
    // The last view's (or frame's) passes read and wrote these: done before this cull's clear.
    barrier(cmd, VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    vkCmdFillBuffer(cmd, s.counts.buffer, 0, (u64)s.cap_groups * 4, 0);
    barrier(cmd, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, 0, 1, &s.sets[fi][vi], 0, nullptr);
    const VkPipelineStageFlags2 cs = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    const VkAccessFlags2 rw = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    u32 blocks = (w.instances.len + kR3Group - 1) / kR3Group;
    if (blocks) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.cs_cull);
        vkCmdDispatch(cmd, blocks, 1, 1);
    }
    barrier(cmd, cs, rw, cs, rw);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.cs_scan);
    vkCmdDispatch(cmd, 1, 1, 1);
    barrier(cmd, cs, rw, cs, rw);
    if (blocks) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.cs_scatter);
        vkCmdDispatch(cmd, blocks, 1, 1);
    }
    // The blended list (3D slice 5): keys from where the cull placed each row, a bitonic sort of
    // the pairs over the list padded to a power of two, then the draws in the sorted order.
    u32 nb = rw3_blend_items(w);
    if (nb) {
        u32 size = 1;
        while (size < nb) size *= 2;
        struct { u32 count, size, j, k, instances, pad[3]; } push{nb, size, 0, 0, w.blended.len < nb ? w.blended.len : nb, {}};
        u32 groups = (size + kR3Group - 1) / kR3Group;
        rb_label_begin(r, cmd, "blend3");
        barrier(cmd, cs, rw, cs, rw);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.cs_blend_keys);
        vkCmdPushConstants(cmd, s.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
        vkCmdDispatch(cmd, groups, 1, 1);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.cs_blend_sort);
        for (push.k = 2; push.k <= size; push.k *= 2)
            for (push.j = push.k / 2; push.j > 0; push.j /= 2) {
                barrier(cmd, cs, rw, cs, rw);
                vkCmdPushConstants(cmd, s.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
                vkCmdDispatch(cmd, groups, 1, 1);
            }
        barrier(cmd, cs, rw, cs, rw);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.cs_blend_draws);
        vkCmdPushConstants(cmd, s.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
        vkCmdDispatch(cmd, (nb + kR3Group - 1) / kR3Group, 1, 1);
        rb_label_end(r, cmd);
    }
    barrier(cmd, cs, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    rb_label_end(r, cmd);
}

// A resolve writes its destination, depth too, in the color attachment output stage.
const VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                                           VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
const VkAccessFlags2 kDepthAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
const VkPipelineStageFlags2 kColorStages = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
const VkAccessFlags2 kColorAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

// Whether the views share the target: more than one, or one short of the whole of it. Then
// world_begin clears the whole target once and each view loads it, where one view over all of
// it clears as its pass begins. A clear of part of an image is a write of each of its pixels;
// of the whole, the driver may only mark it cleared (0.9 ms of a 2560 x 1440 frame on the
// laptop's Radeon, docs/design/render3-notes.md, "3D slice 5").
bool shared_target(const R3& s) {
    const RenderWorld3& w = s.world;
    if (w.view_count != 1) return true;
    const ViewPixels3& p = s.rects[0];
    return p.x0 || p.y0 || p.x1 != s.extent.width || p.y1 != s.extent.height;
}

// Before the first view: the targets as attachments; what they held last frame is not wanted.
// Several views: cleared whole, to nothing and the far plane, by a pass with no draws.
void world_begin(Renderer* r, R3& s, FrameInFlight& f) {
    VkCommandBuffer cmd = f.cmd;
    if (!s.blank_ready) { // once: the layout the depth binding names it in; never written
        image_barrier(cmd, s.blank_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        s.blank_ready = true;
    }
    // The last frame's composite read the target.
    image_barrier(cmd, s.target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                  kColorStages, kColorAccess, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    image_barrier(cmd, s.depth.image, g_depth_aspect, kDepthStages | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, kDepthStages, kDepthAccess, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    if (s.samples > 1) {
        image_barrier(cmd, s.ms_target.image, VK_IMAGE_ASPECT_COLOR_BIT, kColorStages, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, kColorStages, kColorAccess, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        image_barrier(cmd, s.ms_depth.image, g_depth_aspect, kDepthStages, kDepthAccess, VK_IMAGE_LAYOUT_UNDEFINED, kDepthStages,
                      kDepthAccess, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    }
    if (!shared_target(s)) return;
    // The images the views draw into: the samples under MSAA (the resolve writes the rest).
    bool ms = s.samples > 1;
    VkRenderingAttachmentInfo color{};
    color.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView   = ms ? s.ms_target.view : s.target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = VkClearColorValue{{0, 0, 0, 0}};
    VkRenderingAttachmentInfo depth{};
    depth.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView   = ms ? s.ms_depth.view : s.depth.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {0.0f, 0};
    VkRenderingInfo ri{};
    ri.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea           = {{0, 0}, s.extent};
    ri.layerCount           = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments    = &color;
    ri.pDepthAttachment     = &depth;
    VkRenderingAttachmentInfo stencil = depth;
    if (g_stencil) ri.pStencilAttachment = &stencil;
    rb_label_begin(r, cmd, "world3 clear");
    vkCmdBeginRendering(cmd, &ri);
    vkCmdEndRendering(cmd);
    rb_label_end(r, cmd);
    barrier(cmd, kColorStages | kDepthStages, kColorAccess | kDepthAccess, kColorStages | kDepthStages, kColorAccess | kDepthAccess);
}

// View `vi`'s groups, multi-draw-indirect a pipeline.
void draw_groups(Renderer* r, R3& s, FrameInFlight& f, u32 vi) {
    RenderWorld3& w = s.world;
    VkCommandBuffer cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    u32 draws = 0;
    VkDescriptorSet sets[2] = {s.sets[fi][vi], f.textures};
    if (w.draw_order.len) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0, nullptr);
        VkDeviceSize zero = 0;
        vkCmdBindIndexBuffer(cmd, s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        u32 bound = 99;
        for (u32 p = 0; p < kR3Pipelines; ++p) {
            if (!w.pipeline_count[p]) continue;
            u32 format = p >= 4 ? 1 : 0;
            if (format != bound) { vkCmdBindVertexBuffers(cmd, 0, 1, format ? &s.qvertices.buffer : &s.vertices.buffer, &zero); bound = format; }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipes[p]);
            // Its groups that take decals first, writing 0 into the stencil, then those that
            // take none, writing 1 (3D slice 5).
            u32 first = w.pipeline_first[p], n = w.pipeline_count[p];
            u32 runs[2][2] = {{first, g_stencil ? w.pipeline_decals[p] : n}, {first + w.pipeline_decals[p], n - w.pipeline_decals[p]}};
            for (u32 k = 0; k < (g_stencil ? 2u : 1u); ++k) {
                u32 at = runs[k][0], count = runs[k][1];
                if (g_stencil) vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, k);
                if (!count) continue;
                if (r->multi_draw_indirect) {
                    vkCmdDrawIndexedIndirect(cmd, s.indirect.buffer, (u64)at * kDrawStride, count, kDrawStride);
                    ++draws;
                } else {
                    for (u32 d = at; d < at + count; ++d, ++draws)
                        vkCmdDrawIndexedIndirect(cmd, s.indirect.buffer, (u64)d * kDrawStride, 1, kDrawStride);
                }
            }
        }
    }
    KV_COUNTER("3d indirect draws", draws);
}

// View `vi`'s sky where nothing was drawn, then its blended list, far to near (3D slice 5): a
// draw a slot, none for a slot culled in this view.
void draw_rest(Renderer* r, R3& s, FrameInFlight& f, u32 vi) {
    RenderWorld3& w = s.world;
    VkCommandBuffer cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    const View3& v = w.views[vi];
    VkDescriptorSet sets[2] = {s.sets[fi][vi], f.textures};
    // The decals over the opaque (3D slice 5), multiplied first, then over: a box each, its back
    // faces, where the stencil says the surface takes them.
    if (u32 nd = w.decals.len) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0, nullptr);
        u32 mul = w.decals_multiply;
        if (mul) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.decal_mul);
            vkCmdDraw(cmd, 36, mul, 0, 0);
        }
        if (nd > mul) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.decal_alpha);
            vkCmdDraw(cmd, 36, nd - mul, 0, mul);
        }
        KV_COUNTER("3d decals", nd);
    }
    if (v.env.sky != Sky3::None) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.sky);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    if (u32 nb = rw3_blend_items(w)) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.blend);
        if (r->multi_draw_indirect) {
            vkCmdDrawIndirect(cmd, s.blend_draws.buffer, 0, nb, 16);
        } else {
            for (u32 k = 0; k < nb; ++k) vkCmdDrawIndirect(cmd, s.blend_draws.buffer, (u64)k * 16, 1, 16);
        }
    }
}

// View `vi`'s pass over its rectangle: cleared to its clear (or, over the view before, its
// color kept), its groups drawn, its sky, its blended list. Split around a read of the depth
// (3D slice 5) when this frame has a reader: the first pass draws the groups, stores what the
// second loads, and resolves the depth under MSAA; the depth is then read-only, sampled by the
// second pass's fragments and tested by its draws, which write none.
void world_view(Renderer* r, R3& s, FrameInFlight& f, u32 vi) {
    RenderWorld3& w = s.world;
    VkCommandBuffer cmd = f.cmd;
    const View3& v = w.views[vi];
    const ViewPixels3& px = s.rects[vi];
    bool ms = s.samples > 1;
    bool split = s.depth_read;
    // The view before wrote the attachments, and its resolve the targets: done first.
    if (vi) barrier(cmd, kColorStages | kDepthStages, kDepthAccess, kColorStages | kDepthStages, kColorAccess | kDepthAccess);
    rb_label_begin(r, cmd, "world3");
    bool keep = v.over_previous;                                                // this view keeps the color under it
    bool kept = vi + 1 < w.view_count && w.views[vi + 1].over_previous;          // the next view keeps this one's
    bool shared = shared_target(s);                                             // cleared whole by world_begin
    VkRenderingAttachmentInfo color{};
    color.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView   = s.target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // Its own clear only where it has one to make: a color, or the depth under a view over it.
    color.loadOp      = keep || (shared && !v.clear) ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = v.clear ? VkClearColorValue{{v.clear_color.r, v.clear_color.g, v.clear_color.b, v.clear_color.a}} : VkClearColorValue{{0, 0, 0, 0}};
    VkRenderingAttachmentInfo depth{};
    depth.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView   = s.depth.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp      = shared && !keep ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp     = VK_ATTACHMENT_STORE_OP_STORE; // debug3 tests against it after the composite
    depth.clearValue.depthStencil = {0.0f, 0};          // reverse-Z: far
    if (ms) { // drawn into the samples, resolved into the target (their average) and the depth (the nearest, where the device can)
        color.imageView = s.ms_target.view;
        color.storeOp = kept || split ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE; // the samples, for the view over this one or the second pass
        if (!split) { // the second pass resolves the color
            color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            color.resolveImageView = s.target.view;
            color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        depth.imageView = s.ms_depth.view;
        depth.storeOp = split ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE; // its area's alone: the others' stay as world_begin cleared them
        depth.resolveMode = depth_resolve(r);
        depth.resolveImageView = s.depth.view;
        depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    VkRect2D area{{(i32)px.x0, (i32)px.y0}, {px.x1 - px.x0, px.y1 - px.y0}};
    VkRenderingInfo ri{};
    ri.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea           = area; // the clears, the resolves and the stores reach no further
    ri.layerCount           = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments    = &color;
    ri.pDepthAttachment     = &depth;
    // The stencil (3D slice 5), in the same image: cleared, loaded and stored as the depth is.
    VkRenderingAttachmentInfo stencil = stencil_of(r, depth);
    if (g_stencil) ri.pStencilAttachment = &stencil;
    VkViewport vp{(f32)px.x0, (f32)px.y0, (f32)(px.x1 - px.x0), (f32)(px.y1 - px.y0), 0.0f, 1.0f};
    vkCmdBeginRendering(cmd, &ri);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &area);
    draw_groups(r, s, f, vi);
    if (!split) {
        draw_rest(r, s, f, vi);
        vkCmdEndRendering(cmd);
        rb_label_end(r, cmd);
        return;
    }
    vkCmdEndRendering(cmd);
    // The first pass's stores before the second's loads; the depth (or its resolve) made readable.
    barrier(cmd, kColorStages | kDepthStages, kColorAccess | kDepthAccess, kColorStages | kDepthStages, kColorAccess | kDepthAccess);
    image_barrier(cmd, s.depth.image, g_depth_aspect, kDepthStages, kDepthAccess, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                  kDepthStages | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    if (ms) {
        color.storeOp = kept ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        color.resolveImageView = s.target.view;
        color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depth.resolveMode = VK_RESOLVE_MODE_NONE; // resolved by the first pass, and being read
        depth.resolveImageView = VK_NULL_HANDLE;
    } else {
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE; // read-only: kept as the first pass stored it
    }
    stencil = stencil_of(r, depth);
    rb_label_begin(r, cmd, "world3 after the depth");
    vkCmdBeginRendering(cmd, &ri);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &area);
    draw_rest(r, s, f, vi);
    vkCmdEndRendering(cmd);
    rb_label_end(r, cmd);
    // The depth an attachment again, for the next view and world_end.
    image_barrier(cmd, s.depth.image, g_depth_aspect, kDepthStages | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, kDepthStages, kDepthAccess, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    rb_label_end(r, cmd);
}

// After the last view: the target for the composite, the depth for debug3's lines.
void world_end(R3& s, FrameInFlight& f) {
    VkCommandBuffer cmd = f.cmd;
    image_barrier(cmd, s.target.image, VK_IMAGE_ASPECT_COLOR_BIT, kColorStages, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image_barrier(cmd, s.depth.image, g_depth_aspect, VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    // Other layouts were bound, and a resolve may use push constants of the driver's own: the
    // sprites push theirs again (their block is otherwise pushed once a frame, at the sort).
    f.push_stale = true;
}

#if KV_DEV
// The debug lines' layout and pipeline, on first use and when the output's format moves.
bool fit_debug(Renderer* r, R3& s) {
    if (!s.debug_set_layout) {
        if (!rb_load_shader(r, "debug3.spv", &s.debug_shader)) return false;
        VkDescriptorSetLayoutBinding b[3]{};
        for (u32 i = 0; i < 3; ++i) {
            b[i].binding = i;
            b[i].descriptorCount = 1;
            b[i].descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            b[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo lci{};
        lci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        lci.bindingCount = 3;
        lci.pBindings = b;
        VK_CHECK(vkCreateDescriptorSetLayout(r->device, &lci, nullptr, &s.debug_set_layout));
        VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &s.debug_set_layout;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &range;
        VK_CHECK(vkCreatePipelineLayout(r->device, &plci, nullptr, &s.debug_layout));
        constexpr u32 kSets = kFramesInFlight * kR3MaxViews;
        VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * kSets}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets}};
        VkDescriptorPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pci.maxSets = kSets;
        pci.poolSizeCount = 2;
        pci.pPoolSizes = sizes;
        VK_CHECK(vkCreateDescriptorPool(r->device, &pci, nullptr, &s.debug_pool));
        VkDescriptorSetLayout ls[kSets];
        for (u32 i = 0; i < kSets; ++i) ls[i] = s.debug_set_layout;
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = s.debug_pool;
        ai.descriptorSetCount = kSets;
        ai.pSetLayouts = ls;
        VK_CHECK(vkAllocateDescriptorSets(r->device, &ai, &s.debug_sets[0][0]));
    }
    if (s.debug_pipe && s.debug_format == r->swapchain.format) return true;
    if (s.debug_pipe) rb_defer_destroy(r, Garbage::PipelineKind, (u64)s.debug_pipe);
    VkPipelineColorBlendAttachmentState alpha{};
    alpha.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    alpha.blendEnable         = VK_TRUE;
    alpha.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    alpha.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    alpha.colorBlendOp        = VK_BLEND_OP_ADD;
    alpha.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    alpha.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    alpha.alphaBlendOp        = VK_BLEND_OP_ADD;
    s.debug_pipe = make_graphics(r, s.debug_layout, s.debug_shader, "vs_debug", s.debug_shader, "fs_debug", 0, false, r->swapchain.format, alpha, "debug3");
    s.debug_format = r->swapchain.format;
    return s.debug_pipe != VK_NULL_HANDLE;
}

// The lines debug3 handed over, in view `vi`'s rectangle after its composite, in the same
// pass, tested against its depth. The caller forgets them after the last view.
void debug_lines(Renderer* r, R3& s, FrameInFlight& f, u32 vi, bool* uploaded) {
    Array<DebugLine3>& lines = s.world.debug_lines;
    if (!lines.len) return;
    u32 fi = (u32)(&f - r->frames);
    u64 bytes = (u64)lines.len * sizeof(DebugLine3);
    if (!fit_debug(r, s)) return;
    Buffer& lb = s.debug_lines[fi];
    if (!*uploaded) {
        if (lb.size < bytes) {
            if (lb.buffer) rb_defer_destroy_buffer(r, lb);
            u64 want = bytes < 64 * 1024 ? 64 * 1024 : bytes * 2;
            if (!rb_create_host_buffer(r, want, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, lb)) return;
            rb_name(r, VK_OBJECT_TYPE_BUFFER, (u64)lb.buffer, "debug3 lines");
        }
        memcpy(lb.mapped, lines.data, bytes);
        *uploaded = true;
    }
    VkDescriptorBufferInfo li{lb.buffer, 0, VK_WHOLE_SIZE}, vi_info{s.views[fi][vi].buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo di{};
    di.imageView = s.depth.read;
    di.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet w[3]{};
    for (u32 i = 0; i < 3; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = s.debug_sets[fi][vi];
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    w[0].pBufferInfo = &li;
    w[1].pBufferInfo = &vi_info;
    w[2].pImageInfo = &di;
    vkUpdateDescriptorSets(r->device, 3, w, 0, nullptr);
    const ViewPixels3& px = s.rects[vi];
    // The quad's size in pixels is the view's rectangle's; the depth is the target's, which is
    // the output's size here.
    struct { f32 w, h, scale, pad; } push{(f32)(px.x1 - px.x0), (f32)(px.y1 - px.y0),
                                         (f32)s.extent.width / (f32)(r->swapchain.extent.width ? r->swapchain.extent.width : 1), 0.0f};
    VkCommandBuffer cmd = f.cmd;
    rb_label_begin(r, cmd, "debug3");
    VkViewport vp{(f32)px.x0, (f32)px.y0, (f32)(px.x1 - px.x0), (f32)(px.y1 - px.y0), 0.0f, 1.0f};
    VkRect2D scissor{{(i32)px.x0, (i32)px.y0}, {px.x1 - px.x0, px.y1 - px.y0}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.debug_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.debug_layout, 0, 1, &s.debug_sets[fi][vi], 0, nullptr);
    vkCmdPushConstants(cmd, s.debug_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdDraw(cmd, 6, lines.len, 0, 0);
    rb_label_end(r, cmd);
}
#endif

// The composite's set: the world target, once a frame before any view's composite binds it
// (a set written after it is bound spoils the command buffer).
void write_composite_set(Renderer* r, R3& s, FrameInFlight& f) {
    u32 fi = (u32)(&f - r->frames);
    VkDescriptorImageInfo image{};
    image.imageView   = s.target.view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet wd{};
    wd.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wd.dstSet          = s.comp_sets[fi];
    wd.dstBinding      = 0;
    wd.descriptorCount = 1;
    wd.descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    wd.pImageInfo      = &image;
    vkUpdateDescriptorSets(r->device, 1, &wd, 0, nullptr);
}

// View `vi`'s rectangle of the world target, exposed and tonemapped, over what is below it.
void composite(Renderer* r, R3& s, FrameInFlight& f, u32 vi) {
    VkCommandBuffer cmd = f.cmd;
    u32 fi = (u32)(&f - r->frames);
    const View3& v = s.world.views[vi];
    const ViewPixels3& px = s.rects[vi];
    struct { f32 exposure; u32 tonemap; f32 scale; u32 pad; } push{v.exposure, (u32)v.tonemap, 1.0f, 0};
    rb_label_begin(r, cmd, "composite3");
    VkViewport vp{0.0f, 0.0f, (f32)r->swapchain.extent.width, (f32)r->swapchain.extent.height, 0.0f, 1.0f};
    VkRect2D scissor{{(i32)px.x0, (i32)px.y0}, {px.x1 - px.x0, px.y1 - px.y0}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.composite);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.comp_layout, 0, 1, &s.comp_sets[fi], 0, nullptr);
    vkCmdPushConstants(cmd, s.comp_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    rb_label_end(r, cmd);
    f.push_stale = true; // another layout's push block: the sprites push theirs again
}

bool frame3(Renderer* r, FrameInFlight* f, const RenderView& view, Rc3Point at, i32* layer) {
    R3* s = g_r3;
    if (!s) return false;
    switch (at) {
    case Rc3Point::Destroy:
        destroy_now(r, *s);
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
        if (!fit_samples(r, *s, s->world.views[0].samples) || !fit_targets(r, *s, f->width, f->height) || !fit_composite(r, *s)) return false;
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
    case Rc3Point::World:
        if (!s->drawing) return false;
        world_begin(r, *s, *f);
        if (!write_particles(r, *s, (u32)(f - r->frames))) { s->world.particles.clear(); s->world.particle_runs.clear(); s->world.particle_items.clear(); s->world.soft_runs = 0; }
        if (!write_decals(r, *s, (u32)(f - r->frames))) { s->world.decals.clear(); s->world.decals_multiply = 0; }
        s->depth_read = rw3_reads_depth(s->world); // soft particles or decals read the opaque's depth: each view's pass is split around it
        rw3_palette_rows(s->world, (f32*)s->palettes[(u32)(f - r->frames)].mapped, kR3MaxPalette); // the frame's poses, every view's
        for (u32 v = 0; v < s->world.view_count; ++v) {
            const ViewPixels3& px = s->rects[v];
            if (px.x1 <= px.x0 || px.y1 <= px.y0) continue;
            compute(r, *s, *f, view, v);
            world_view(r, *s, *f, v);
        }
        world_end(*s, *f);
        write_composite_set(r, *s, *f);
        return false;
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
            composite(r, *s, *f, v);
#if KV_DEV
            debug_lines(r, *s, *f, v, &uploaded);
#endif
        }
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
    if (!rw3_init(g_r3->world, r->general)) { KV_ERROR("vulkan", "the 3D world could not be made"); return nullptr; }
    g_r3->world.frames_in_flight = kFramesInFlight;
    g_r3->world.blend_supported = true; // 3D slice 5: sorted blending
    return &g_r3->world;
}

} } // namespace kv::KV_RB_NS
