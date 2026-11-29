// Korvid renderer-vulkan: the swapchain and the frames in flight. Recreation is fenced:
// the new chain is built with the old as oldSwapchain, and the old chain, its views and
// its per-image semaphores retire through the garbage queue of the frame being recorded,
// whose fence passes after every earlier frame on the queue. Nothing waits for the device
// to idle except renderer_destroy.
#include "renderer_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/time.h"

namespace kv { namespace KV_RB_NS {

namespace {

// Queues a chain's objects for destruction after the frame and forgets them.
void retire_chain(Renderer* r, Swapchain& s) {
    for (VkSemaphore sem : s.present) rb_defer_destroy(r, Garbage::SemaphoreKind, (u64)sem);
    for (VkImageView v : s.views) rb_defer_destroy(r, Garbage::ImageViewKind, (u64)v);
    rb_defer_destroy(r, Garbage::SwapchainKind, (u64)s.handle);
    s.present.clear();
    s.views.clear();
    s.images.clear();
    s.handle = VK_NULL_HANDLE;
    s.extent = {0, 0};
}

// Builds a chain for a surface at its size now: the main window's, or another's (`label`
// names it in the log; `generation` counts its rebuilds). Returns true with a zero extent
// when the window has no area (minimized); the caller then skips the frame.
bool create_chain(Renderer* r, VkSurfaceKHR surface, Swapchain& s, u32 want_width, u32 want_height, bool transparent, u32& generation, const char* label) {
    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(r->gpu, surface, &caps));

    // Wayland leaves currentExtent undefined; the window's pixel size decides then.
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width  = want_width;
        extent.height = want_height;
    }
    extent.width  = extent.width  < caps.minImageExtent.width  ? caps.minImageExtent.width  :
                    extent.width  > caps.maxImageExtent.width  ? caps.maxImageExtent.width  : extent.width;
    extent.height = extent.height < caps.minImageExtent.height ? caps.minImageExtent.height :
                    extent.height > caps.maxImageExtent.height ? caps.maxImageExtent.height : extent.height;
    if (extent.width == 0 || extent.height == 0) {
        if (s.handle) retire_chain(r, s);
        return true;
    }

    u32 fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(r->gpu, surface, &fmt_count, nullptr);
    Array<VkSurfaceFormatKHR> formats;
    formats.push_n(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(r->gpu, surface, &fmt_count, formats.data);
    VkSurfaceFormatKHR chosen = formats[0];
    for (u32 i = 0; i < fmt_count; ++i) {
        if ((formats[i].format == VK_FORMAT_B8G8R8A8_SRGB || formats[i].format == VK_FORMAT_R8G8B8A8_SRGB) &&
            formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = formats[i]; break; }
    }
    formats.free();

    u32 mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(r->gpu, surface, &mode_count, nullptr);
    Array<VkPresentModeKHR> modes;
    modes.push_n(mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(r->gpu, surface, &mode_count, modes.data);
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR; // always available
    // Another window than the main one is drawn when it changes, and paces nothing: under
    // FIFO each of its images waits its turn, one a refresh, so changes that come faster (a
    // live resize under GNOME, a configure every 3 ms with a fast mouse) queued up and the
    // window fell further behind the pointer the longer it was dragged (engine slice 17,
    // KR67). MAILBOX shows the newest at the next refresh, without tearing.
    if (r->vsync && &s != &r->swapchain)
        for (u32 i = 0; i < mode_count; ++i)
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) present_mode = modes[i];
    if (!r->vsync) {
        for (u32 i = 0; i < mode_count; ++i)
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) present_mode = modes[i];
        if (present_mode == VK_PRESENT_MODE_FIFO_KHR)
            for (u32 i = 0; i < mode_count; ++i)
                if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) present_mode = modes[i];
    }
    modes.free();

    u32 image_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && image_count > caps.maxImageCount) image_count = caps.maxImageCount;

    VkSwapchainKHR old = s.handle;
    VkSwapchainCreateInfoKHR ci{};
    ci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface          = surface;
    ci.minImageCount    = image_count;
    ci.imageFormat      = chosen.format;
    ci.imageColorSpace  = chosen.colorSpace;
    ci.imageExtent      = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // screenshots
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // A phone's screen is turned against its panel (a landscape game on a portrait panel),
    // and currentTransform says by how much. Passing it back promises to draw already
    // rotated, which nothing here does; identity has the compositor turn the image. Correct
    // everywhere, at a cost on a real device that pre-rotation would save (slice 8, R7).
    bool unrotated = caps.currentTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR &&
                     (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    ci.preTransform     = unrotated ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    // Opaque where the surface offers it (every desktop does); Android's often offer only
    // "inherit", which for an app's own window is opaque. A transparent window's frame is
    // premultiplied (the sprite and UI blends keep it so, over a clear of nothing), and is
    // presented so where the surface takes it: Wayland's and a composited X11's do.
    bool premultiplied = transparent && (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
    if (transparent && !premultiplied && generation == 0)
        KV_INFO("vulkan", "a transparent window, and a surface that composites no premultiplied alpha (it offers 0x%x): the frame is presented opaque",
                (u32)caps.supportedCompositeAlpha);
    ci.compositeAlpha   = premultiplied ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR :
                          (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR :
                          (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR :
                          VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    ci.presentMode      = present_mode;
    ci.clipped          = VK_TRUE;
    ci.oldSwapchain     = old;

    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkResult res = vkCreateSwapchainKHR(r->device, &ci, nullptr, &sc);
    if (old) retire_chain(r, s); // the old chain may still be presenting: it goes with the frame
    if (res != VK_SUCCESS) {
        KV_ERROR("vulkan", "vkCreateSwapchainKHR: %s", vk_result_name(res));
        return false;
    }
    s.handle = sc;
    s.format = chosen.format;
    s.unrotated = unrotated;
    s.extent = extent;

    u32 n = 0;
    vkGetSwapchainImagesKHR(r->device, sc, &n, nullptr);
    s.images.push_n(n);
    vkGetSwapchainImagesKHR(r->device, sc, &n, s.images.data);
    for (u32 i = 0; i < n; ++i) {
        rb_name(r, VK_OBJECT_TYPE_IMAGE, (u64)s.images[i], "swapchain image");
        VkImageViewCreateInfo vci{};
        vci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image            = s.images[i];
        vci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vci.format           = s.format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view;
        VK_CHECK(vkCreateImageView(r->device, &vci, nullptr, &view));
        s.views.push(view);

        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore sem;
        VK_CHECK(vkCreateSemaphore(r->device, &sci, nullptr, &sem));
        s.present.push(sem);
    }
    // A live resize rebuilds this every frame; only the first one is worth an INFO line.
    log_write(generation++ == 0 ? LogLevel::Info : LogLevel::Debug, "vulkan",
              "%s %ux%u, %u images, format %d, %s%s", label, extent.width, extent.height, n,
              (int)s.format, present_mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" :
              present_mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "immediate",
              premultiplied ? ", premultiplied alpha" : "");
    return true;
}

} // namespace

bool rb_recreate_swapchain(Renderer* r) {
    VkFormat before = r->swapchain.format;
    if (!create_chain(r, r->surface, r->swapchain, r->want_width, r->want_height, r->transparent, r->swapchain_generation, "swapchain")) return false;
    r->swapchain_dirty = false;
    if (r->swapchain.handle && (before != r->swapchain.format || !r->pipelines[0])) {
        rb_defer_destroy_pipelines(r);
        if (!rb_create_pipelines(r)) return false;
    }
    return true;
}

// Device idle only.
static void destroy_chain_now(Renderer* r, Swapchain& s) {
    for (VkSemaphore sem : s.present) vkDestroySemaphore(r->device, sem, nullptr);
    for (VkImageView v : s.views) vkDestroyImageView(r->device, v, nullptr);
    if (s.handle) vkDestroySwapchainKHR(r->device, s.handle, nullptr);
    s.present.free();
    s.views.free();
    s.images.free();
    s.handle = VK_NULL_HANDLE;
    s.extent = {0, 0};
}

void rb_destroy_swapchain_now(Renderer* r) { destroy_chain_now(r, r->swapchain); }

// ---- other windows' surfaces ------------------------------------------------------------
// Each its own VkSurfaceKHR and chain, made as the main one is, and an acquire semaphore a
// frame in flight. The pipelines are the main chain's format's: a surface whose chain has
// another is not drawn (logged once).

bool rb_surface_create(Renderer* r, Surface& s) {
    if (!vk_platform_create_surface(s.native, r->instance, &s.surface)) return false;
    VkBool32 present = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(r->gpu, r->queue_family, s.surface, &present);
    if (!present) { KV_ERROR("vulkan", "surface %u cannot be presented to from the renderer's queue", r->surface_at); return false; }
    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (VkSemaphore& sem : s.acquire) VK_CHECK(vkCreateSemaphore(r->device, &sci, nullptr, &sem));
    s.generation = 0;
    s.told = false;
    return true;
}

void rb_surface_destroy(Renderer* r, Surface& s) {
    if (r->device) vkDeviceWaitIdle(r->device); // its images and semaphores may be in a frame in flight
    // Retired chains of it are in the frames' garbage, made from its surface: they go first.
    for (FrameInFlight& f : r->frames) { f.garbage_owned = f.garbage.len; rc_run_garbage(r, f); }
    destroy_chain_now(r, s.chain);
    for (VkSemaphore& sem : s.acquire) {
        if (sem) vkDestroySemaphore(r->device, sem, nullptr);
        sem = VK_NULL_HANDLE;
    }
    if (s.surface) vkDestroySurfaceKHR(r->instance, s.surface, nullptr);
    s.surface = VK_NULL_HANDLE;
}

bool rb_surface_acquire(Renderer* r, FrameInFlight& f, Surface& s, f64* waited) {
    char label[32];
    format(label, sizeof label, "surface %u", r->surface_at);
    if ((s.resized || !s.chain.handle) && !create_chain(r, s.surface, s.chain, s.want_width, s.want_height, s.transparent, s.generation, label)) return false;
    s.have_image = false;
    s.passed = false;
    s.width  = s.chain.extent.width;
    s.height = s.chain.extent.height;
    if (!s.chain.handle || !r->ui_pipeline) return true;
    if (s.chain.format != r->swapchain.format) {
        if (!s.told) KV_ERROR("vulkan", "surface %u's format (%d) is not the main window's (%d): it is not drawn", r->surface_at, (int)s.chain.format, (int)r->swapchain.format);
        s.told = true;
        return true;
    }
    KV_ZONE_WAIT("acquire surface");
    f64 t = time_now();
    // Not waited for (engine slice 17, KR67): with FIFO a compositor that holds this window's
    // images (a resize under GNOME) would hold every window and the ticks for the frame's
    // whole deadline, every frame. No image now is drawn at a later frame.
    VkResult acq = vkAcquireNextImageKHR(r->device, s.chain.handle, 0, s.acquire[&f - r->frames], VK_NULL_HANDLE, &s.image);
    *waited += time_now() - t;
    if (acq == VK_TIMEOUT || acq == VK_NOT_READY) { s.passed = true; return true; }
    if (acq == VK_ERROR_OUT_OF_DATE_KHR) { s.resized = true; return true; } // rebuilt at its next frame
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
        KV_ERROR("vulkan", "vkAcquireNextImageKHR (surface %u): %s", r->surface_at, vk_result_name(acq));
        return false;
    }
    s.have_image = true;
    return true;
}

bool rb_surface_present(Renderer* r, FrameInFlight&, Surface& s, f64* waited) {
    KV_ZONE_WAIT("present surface");
    VkPresentInfoKHR pi{};
    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = &s.chain.present[s.image];
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &s.chain.handle;
    pi.pImageIndices      = &s.image;
    f64 t = time_now();
    VkResult pres = vkQueuePresentKHR(r->queue, &pi);
    *waited += time_now() - t;
    if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR) s.resized = true;
    else if (pres != VK_SUCCESS) KV_ERROR("vulkan", "vkQueuePresentKHR (surface %u): %s", r->surface_at, vk_result_name(pres));
    return true;
}

// ---- frames in flight -------------------------------------------------------------------

bool rb_create_frames(Renderer* r) {
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        FrameInFlight& f = r->frames[i];
        VkCommandPoolCreateInfo pci{};
        pci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pci.queueFamilyIndex = r->queue_family;
        VK_CHECK(vkCreateCommandPool(r->device, &pci, nullptr, &f.pool));

        VkCommandBufferAllocateInfo cai{};
        cai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool        = f.pool;
        cai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VK_CHECK(vkAllocateCommandBuffers(r->device, &cai, &f.cmd));

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT; // the first wait passes
        VK_CHECK(vkCreateFence(r->device, &fci, nullptr, &f.fence));

        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(vkCreateSemaphore(r->device, &sci, nullptr, &f.acquire));
    }
    return true;
}

// Device idle only: whatever the frames still hold as garbage can go now.
void rb_destroy_frames(Renderer* r) {
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        FrameInFlight& f = r->frames[i];
        f.garbage_owned = f.garbage.len; // the device is idle: all of it
        rc_run_garbage(r, f);
        f.garbage.free();
        f.dirty_slots.free();
        if (f.acquire) vkDestroySemaphore(r->device, f.acquire, nullptr);
        if (f.fence)   vkDestroyFence(r->device, f.fence, nullptr);
        if (f.pool)    vkDestroyCommandPool(r->device, f.pool, nullptr); // frees the command buffer
        rb_destroy_buffer(r, f.layers);
        rb_destroy_buffer(r, f.ui);
        f = FrameInFlight{};
    }
}

} } // namespace kv::KV_RB_NS
