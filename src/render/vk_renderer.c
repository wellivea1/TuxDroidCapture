#define _GNU_SOURCE

#include "vk_renderer.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TDC_PI 3.14159265358979323846
#define TDC_VK_INFLIGHT_SLOTS   2u
/* One being drawn, one waiting, one on screen and spares for a slow compositor.
 * Without a free slot the preview falls back to a costly CPU copy. */
#define TDC_VK_EXPORT_SLOTS     6u
#define TDC_DRM_FORMAT_ARGB8888 0x34325241u
#define TDC_DRM_FORMAT_MOD_LIN  UINT64_C(0)

typedef struct TdcVkPushConstants {
    float axis[4];
    float region[4];
} TdcVkPushConstants;

typedef struct TdcVkImageRes {
    VkImage        image;
    VkDeviceMemory memory;
    VkImageView    view;
    VkFramebuffer  fb;
    uint32_t       width;
    uint32_t       height;
    VkFormat       format;
} TdcVkImageRes;

/* Reusing one set for alternating PipeWire/V4L2 resolutions forces a GPU
 * queue drain and new image allocations twice per frame. Allocate the second
 * set lazily, and keep the input conversion and readback staging shared. */
typedef struct {
    TdcVkImageRes img_lanczos_h;
    TdcVkImageRes img_bgra_out;
    TdcVkImageRes img_nv12_y;
    TdcVkImageRes img_nv12_uv;
} TdcVkOutputImages;

typedef struct TdcVkBufRes {
    VkBuffer       buffer;
    VkDeviceMemory memory;
    void          *mapped;
    VkDeviceSize   size;
    bool           coherent;
} TdcVkBufRes;

typedef struct TdcVkImportedNv12 {
    VkImage        image;
    VkDeviceMemory memory[2];
    VkImageView    view_y;
    VkImageView    view_uv;
} TdcVkImportedNv12;

typedef struct TdcVkInflight {
    int               sync_fd;
    TdcVkImportedNv12 imported;
    TdcVkHwReleaseFn  hw_release_fn;
    void             *hw_release_ud;
} TdcVkInflight;

typedef struct TdcVkExportPool {
    _Atomic uint32_t refs;
    _Atomic bool     leased[TDC_VK_EXPORT_SLOTS];
    _Atomic uint32_t gen[TDC_VK_EXPORT_SLOTS];
} TdcVkExportPool;

typedef struct TdcVkExportSlot {
    TdcVkImageRes res;
    int           dmabuf_fd;
    uint32_t      offset;
    uint32_t      stride;
    uint32_t      gen;
} TdcVkExportSlot;

typedef struct TdcVkExportLease {
    TdcVkExportPool *pool;
    uint32_t         slot_idx;
    uint32_t         gen;
    int              dmabuf_fd;
    int              sync_fd;
} TdcVkExportLease;

struct TdcVkRenderer {
    TdcVkCapabilities caps;
    VkInstance        instance;
    VkPhysicalDevice  phys_dev;
    VkDevice          device;
    uint32_t          gfx_queue_family;
    VkQueue           gfx_queue;
    VkCommandPool     cmd_pool;
    VkCommandBuffer   cmd_bufs[TDC_VK_INFLIGHT_SLOTS];
    VkCommandBuffer   prev_bufs[TDC_VK_INFLIGHT_SLOTS]; /* Preview behind a camera picture */
    VkFence           fence;
    VkFence           export_fence;

    PFN_vkGetMemoryFdPropertiesKHR pfn_get_mem_fd_props;
    PFN_vkGetMemoryFdKHR           pfn_get_mem_fd;
    PFN_vkGetFenceFdKHR            pfn_get_fence_fd;
    bool                           can_export_dmabuf;
    bool                           can_export_sync_fd;

    VkShaderModule    vert_quad;
    VkShaderModule    frag_color;
    VkShaderModule    frag_scale;
    VkShaderModule    frag_nv12;
    bool              shaders_ready;

    /* Samplers, render passes, descriptor layouts, pipelines */
    VkSampler             samp_nearest;
    VkSampler             samp_linear;
    VkRenderPass          rp_rgba;  /* R8G8B8A8_UNORM (oriented intermediate + lanczos H) */
    VkRenderPass          rp_bgra;  /* B8G8R8A8_UNORM (final BGRA canvas, CLEAR to black) */
    VkRenderPass          rp_r8;    /* R8_UNORM (NV12 Y plane) */
    VkRenderPass          rp_rg8;   /* R8G8_UNORM (NV12 UV plane) */
    VkDescriptorSetLayout dsl_3tex; /* bindings 0,1,2 combined image samplers */
    VkDescriptorSetLayout dsl_1tex; /* binding 0 combined image sampler */
    VkPipelineLayout      pl_3tex;
    VkPipelineLayout      pl_1tex;
    VkPipeline            pipe_color;
    VkPipeline            pipe_scale_rgba;
    VkPipeline            pipe_scale_bgra;
    VkPipeline            pipe_fixed_ewa[2]; /* 3:2 and 2:1 */
    VkPipeline            pipe_nv12_y;
    VkPipeline            pipe_nv12_uv;
    VkDescriptorPool      desc_pool;
    VkDescriptorSet       ds_color[TDC_VK_INFLIGHT_SLOTS];
    VkDescriptorSet       ds_scale_a[TDC_VK_INFLIGHT_SLOTS];
    VkDescriptorSet       ds_scale_b[TDC_VK_INFLIGHT_SLOTS];
    VkDescriptorSet       ds_prev_scale_b[TDC_VK_INFLIGHT_SLOTS];
    VkDescriptorSet       ds_nv12[TDC_VK_INFLIGHT_SLOTS];

    /* Static 2048x2 R32F kernel LUT: row 0 = EWA(d^2), row 1 = Lanczos-3(|x|) */
    TdcVkImageRes         lut_img;
    float                 ewa_lut[TDC_EWA_LUT_ENTRIES];
    float                 kernel_lut_2d[2u * TDC_EWA_LUT_ENTRIES];

    /* Cached dynamic resolution resources (recreated only on dimension/format change) */
    TdcDiagVideoFormat    src_fmt_cached;
    TdcVkImageRes         img_y;
    TdcVkImageRes         img_u;
    TdcVkImageRes         img_v;
    TdcVkImageRes         img_oriented;
    TdcVkOutputImages     outputs[2];
    TdcVkImageRes         img_prev_lanczos_h;
    TdcVkImageRes         img_prev_bgra;

    TdcVkBufRes           staging_up;
    TdcVkBufRes           staging_down;

    /* Async in-flight tracking + zero-copy DMA-BUF preview export ring */
    TdcVkInflight         inflight[TDC_VK_INFLIGHT_SLOTS];
    uint32_t              inflight_cursor;
    TdcVkExportPool      *export_pool;
    TdcVkExportSlot       export_slots[TDC_VK_EXPORT_SLOTS];
    uint32_t              export_cursor;
};

static int dup_cloexec(int fd)
{
    if (fd < 0) {
        return -1;
    }
    return fcntl(fd, F_DUPFD_CLOEXEC, 0);
}

static void set_cloexec(int fd)
{
    if (fd >= 0) {
        int fl = fcntl(fd, F_GETFD);
        if (fl >= 0) {
            (void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
        }
    }
}

static void export_pool_unref(TdcVkExportPool *pool)
{
    if (pool == NULL) {
        return;
    }
    if (atomic_fetch_sub_explicit(&pool->refs, 1u, memory_order_acq_rel) == 1u) {
        free(pool);
    }
}

static void destroy_imported_nv12(VkDevice dev, TdcVkImportedNv12 *imp)
{
    if (imp->view_y != VK_NULL_HANDLE)    vkDestroyImageView(dev, imp->view_y, NULL);
    if (imp->view_uv != VK_NULL_HANDLE)   vkDestroyImageView(dev, imp->view_uv, NULL);
    if (imp->image != VK_NULL_HANDLE)     vkDestroyImage(dev, imp->image, NULL);
    if (imp->memory[0] != VK_NULL_HANDLE) vkFreeMemory(dev, imp->memory[0], NULL);
    if (imp->memory[1] != VK_NULL_HANDLE) vkFreeMemory(dev, imp->memory[1], NULL);
    memset(imp, 0, sizeof(*imp));
}

static void retire_inflight(TdcVkRenderer *vk, uint32_t idx)
{
    TdcVkInflight *slot = &vk->inflight[idx];
    if (slot->sync_fd >= 0) {
        struct pollfd pfd = { .fd = slot->sync_fd, .events = POLLIN, .revents = 0 };
        for (;;) {
            int pr = poll(&pfd, 1u, 2000);
            if (pr < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        close(slot->sync_fd);
        slot->sync_fd = -1;
    }
    destroy_imported_nv12(vk->device, &slot->imported);
    if (slot->hw_release_fn != NULL) {
        TdcVkHwReleaseFn fn = slot->hw_release_fn;
        void *ud = slot->hw_release_ud;
        slot->hw_release_fn = NULL;
        slot->hw_release_ud = NULL;
        fn(ud);
    }
}

static void retire_all_inflight(TdcVkRenderer *vk)
{
    for (uint32_t i = 0u; i < TDC_VK_INFLIGHT_SLOTS; ++i) {
        retire_inflight(vk, i);
    }
}

static double jinc_norm(double x)
{
    double ax = fabs(x);
    if (ax < 1e-8) {
        return 1.0;
    }
    double px = TDC_PI * ax;
    return 2.0 * j1(px) / px;
}

void tdc_ewa_lanczos_sharp_lut(float out_lut[TDC_EWA_LUT_ENTRIES])
{
    if (out_lut == NULL) {
        return;
    }
    const double jinc3_zero = 3.2383154841662362;
    const double blur = 0.9812505837223707;
    const double radius = jinc3_zero * blur;

    for (uint32_t i = 0u; i < TDC_EWA_LUT_ENTRIES; ++i) {
        double d = ((double)i / (double)(TDC_EWA_LUT_ENTRIES - 1u)) * radius;
        double x = d / blur;
        if (x >= jinc3_zero) {
            out_lut[i] = 0.0f;
        } else {
            double w = jinc_norm(x) * jinc_norm(x / jinc3_zero);
            out_lut[i] = (float)w;
        }
    }
}

static bool has_device_ext(const VkExtensionProperties *exts, uint32_t count, const char *name)
{
    for (uint32_t i = 0u; i < count; ++i) {
        if (strcmp(exts[i].extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

static int score_physical_device(VkPhysicalDevice pd, uint32_t *out_gfx_family)
{
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);

    uint32_t qcount = 0u;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, NULL);
    if (qcount == 0u) {
        return -1;
    }
    VkQueueFamilyProperties *qprops = (VkQueueFamilyProperties *)calloc(qcount, sizeof(*qprops));
    if (qprops == NULL) {
        return -1;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, qprops);

    int gfx = -1;
    for (uint32_t i = 0u; i < qcount; ++i) {
        if ((qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0u) {
            gfx = (int)i;
            break;
        }
    }
    free(qprops);
    if (gfx < 0) {
        return -1;
    }
    if (out_gfx_family != NULL) {
        *out_gfx_family = (uint32_t)gfx;
    }

    switch (props.deviceType) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return 1000;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 800;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return 400;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:            return 100;
    default:                                     return 50;
    }
}

static int find_memory_type(VkPhysicalDevice pd, uint32_t type_bits, VkMemoryPropertyFlags props)
{
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0u; i < mp.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0u && (mp.memoryTypes[i].propertyFlags & props) == props) {
            return (int)i;
        }
    }
    return -1;
}

static void destroy_image_res(VkDevice dev, TdcVkImageRes *res)
{
    if (res->fb != VK_NULL_HANDLE)     vkDestroyFramebuffer(dev, res->fb, NULL);
    if (res->view != VK_NULL_HANDLE)   vkDestroyImageView(dev, res->view, NULL);
    if (res->image != VK_NULL_HANDLE)  vkDestroyImage(dev, res->image, NULL);
    if (res->memory != VK_NULL_HANDLE) vkFreeMemory(dev, res->memory, NULL);
    memset(res, 0, sizeof(*res));
}

static void destroy_buf_res(VkDevice dev, TdcVkBufRes *res)
{
    if (res->mapped != NULL && res->memory != VK_NULL_HANDLE) {
        vkUnmapMemory(dev, res->memory);
    }
    if (res->buffer != VK_NULL_HANDLE) vkDestroyBuffer(dev, res->buffer, NULL);
    if (res->memory != VK_NULL_HANDLE) vkFreeMemory(dev, res->memory, NULL);
    memset(res, 0, sizeof(*res));
}

static bool ensure_staging_buf(TdcVkRenderer *vk,
                               TdcVkBufRes *res,
                               VkDeviceSize needed,
                               VkBufferUsageFlags usage,
                               bool prefer_cached)
{
    if (res->buffer != VK_NULL_HANDLE && res->size >= needed) {
        return true;
    }
    retire_all_inflight(vk);
    if (vk->gfx_queue != VK_NULL_HANDLE) {
        (void)vkQueueWaitIdle(vk->gfx_queue);
    }
    destroy_buf_res(vk->device, res);

    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = needed;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk->device, &bci, NULL, &res->buffer) != VK_SUCCESS) {
        return false;
    }

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(vk->device, res->buffer, &req);
    int mtype = -1;
    bool coherent = true;
    if (prefer_cached) {
        /* Prefer HOST_CACHED + HOST_COHERENT (e.g. RADV GTT cached RAM) so CPU
         * readback memcpy runs at full RAM speed instead of uncached WC speed. */
        mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                     | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                     | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (mtype < 0) {
            mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                         | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            if (mtype >= 0) {
                coherent = false;
            }
        }
    }
    if (mtype < 0) {
        mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                     | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        coherent = true;
    }
    if (mtype < 0) {
        destroy_buf_res(vk->device, res);
        return false;
    }

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)mtype;
    if (vkAllocateMemory(vk->device, &mai, NULL, &res->memory) != VK_SUCCESS
        || vkBindBufferMemory(vk->device, res->buffer, res->memory, 0) != VK_SUCCESS
        || vkMapMemory(vk->device, res->memory, 0, needed, 0, &res->mapped) != VK_SUCCESS) {
        destroy_buf_res(vk->device, res);
        return false;
    }
    res->size = needed;
    res->coherent = coherent;
    return true;
}

static bool ensure_image_2d(TdcVkRenderer *vk,
                            TdcVkImageRes *res,
                            uint32_t w,
                            uint32_t h,
                            VkFormat fmt,
                            VkImageUsageFlags usage,
                            VkRenderPass rp_for_fb)
{
    if (res->image != VK_NULL_HANDLE && res->width == w && res->height == h && res->format == fmt) {
        return true;
    }
    retire_all_inflight(vk);
    if (vk->gfx_queue != VK_NULL_HANDLE) {
        (void)vkQueueWaitIdle(vk->gfx_queue);
    }
    destroy_image_res(vk->device, res);

    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent.width = w;
    ici.extent.height = h;
    ici.extent.depth = 1u;
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(vk->device, &ici, NULL, &res->image) != VK_SUCCESS) {
        return false;
    }

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk->device, res->image, &req);
    int mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mtype < 0) {
        mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits, 0u);
    }
    if (mtype < 0) {
        destroy_image_res(vk->device, res);
        return false;
    }

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)mtype;
    if (vkAllocateMemory(vk->device, &mai, NULL, &res->memory) != VK_SUCCESS
        || vkBindImageMemory(vk->device, res->image, res->memory, 0) != VK_SUCCESS) {
        destroy_image_res(vk->device, res);
        return false;
    }

    VkImageViewCreateInfo ivci;
    memset(&ivci, 0, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = res->image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(vk->device, &ivci, NULL, &res->view) != VK_SUCCESS) {
        destroy_image_res(vk->device, res);
        return false;
    }

    if (rp_for_fb != VK_NULL_HANDLE) {
        VkFramebufferCreateInfo fci;
        memset(&fci, 0, sizeof(fci));
        fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fci.renderPass = rp_for_fb;
        fci.attachmentCount = 1u;
        fci.pAttachments = &res->view;
        fci.width = w;
        fci.height = h;
        fci.layers = 1u;
        if (vkCreateFramebuffer(vk->device, &fci, NULL, &res->fb) != VK_SUCCESS) {
            destroy_image_res(vk->device, res);
            return false;
        }
    }

    res->width = w;
    res->height = h;
    res->format = fmt;
    return true;
}

static void cmd_barrier_image_qf(VkCommandBuffer cmd,
                                 VkImage img,
                                 VkImageLayout old_layout,
                                 VkImageLayout new_layout,
                                 VkAccessFlags src_access,
                                 VkAccessFlags dst_access,
                                 VkPipelineStageFlags src_stage,
                                 VkPipelineStageFlags dst_stage,
                                 uint32_t src_qf,
                                 uint32_t dst_qf)
{
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = old_layout;
    b.newLayout = new_layout;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.srcQueueFamilyIndex = src_qf;
    b.dstQueueFamilyIndex = dst_qf;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1u;
    b.subresourceRange.layerCount = 1u;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1u, &b);
}

static void cmd_barrier_image(VkCommandBuffer cmd,
                              VkImage img,
                              VkImageLayout old_layout,
                              VkImageLayout new_layout,
                              VkAccessFlags src_access,
                              VkAccessFlags dst_access,
                              VkPipelineStageFlags src_stage,
                              VkPipelineStageFlags dst_stage)
{
    cmd_barrier_image_qf(cmd, img, old_layout, new_layout,
                         src_access, dst_access, src_stage, dst_stage,
                         VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
}

static VkRenderPass create_render_pass(VkDevice dev,
                                       VkFormat fmt,
                                       VkAttachmentLoadOp load_op,
                                       VkImageLayout final_layout)
{
    VkAttachmentDescription att;
    memset(&att, 0, sizeof(att));
    att.format = fmt;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = load_op;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = final_layout;

    VkAttachmentReference ref = { .attachment = 0u, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub;
    memset(&sub, 0, sizeof(sub));
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1u;
    sub.pColorAttachments = &ref;

    VkSubpassDependency deps[2];
    memset(deps, 0, sizeof(deps));
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0u;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                         | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                         | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT
                          | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                          | VK_ACCESS_TRANSFER_READ_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0u;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rpci;
    memset(&rpci, 0, sizeof(rpci));
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1u;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 2u;
    rpci.pDependencies = deps;

    VkRenderPass rp = VK_NULL_HANDLE;
    return (vkCreateRenderPass(dev, &rpci, NULL, &rp) == VK_SUCCESS) ? rp : VK_NULL_HANDLE;
}

static VkPipeline create_quad_pipeline(VkDevice dev,
                                       VkShaderModule vert,
                                       VkShaderModule frag,
                                       VkPipelineLayout layout,
                                       VkRenderPass rp,
                                       uint32_t ewa_grid)
{
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";
    VkSpecializationMapEntry grid_entry = {0, 0, sizeof(ewa_grid)};
    VkSpecializationInfo grid_info = {1, &grid_entry, sizeof(ewa_grid), &ewa_grid};
    if (ewa_grid)
        stages[1].pSpecializationInfo = &grid_info;

    VkPipelineVertexInputStateCreateInfo vis;
    memset(&vis, 0, sizeof(vis));
    vis.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ias;
    memset(&ias, 0, sizeof(ias));
    ias.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ias.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

    VkPipelineViewportStateCreateInfo vps;
    memset(&vps, 0, sizeof(vps));
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u;
    vps.scissorCount = 1u;

    VkPipelineRasterizationStateCreateInfo rs;
    memset(&rs, 0, sizeof(rs));
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms;
    memset(&ms, 0, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba;
    memset(&cba, 0, sizeof(cba));
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                         | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo cb;
    memset(&cb, 0, sizeof(cb));
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1u;
    cb.pAttachments = &cba;

    const VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds;
    memset(&ds, 0, sizeof(ds));
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    ds.dynamicStateCount = 2u;
    ds.pDynamicStates = dyn_states;

    VkGraphicsPipelineCreateInfo pci;
    memset(&pci, 0, sizeof(pci));
    pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount = 2u;
    pci.pStages = stages;
    pci.pVertexInputState = &vis;
    pci.pInputAssemblyState = &ias;
    pci.pViewportState = &vps;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pColorBlendState = &cb;
    pci.pDynamicState = &ds;
    pci.layout = layout;
    pci.renderPass = rp;

    VkPipeline pipe = VK_NULL_HANDLE;
    return (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &pci, NULL, &pipe) == VK_SUCCESS)
               ? pipe
               : VK_NULL_HANDLE;
}

static VkShaderModule load_spv_module(VkDevice device, const char *dir, const char *filename)
{
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, filename);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return VK_NULL_HANDLE;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return VK_NULL_HANDLE;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return VK_NULL_HANDLE;
    }
    long sz = ftell(fp);
    if (sz <= 0 || (sz % 4L) != 0L || sz > 4L * 1024L * 1024L) {
        fclose(fp);
        return VK_NULL_HANDLE;
    }
    rewind(fp);

    uint32_t *words = (uint32_t *)malloc((size_t)sz);
    if (words == NULL) {
        fclose(fp);
        return VK_NULL_HANDLE;
    }
    size_t got = fread(words, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(words);
        return VK_NULL_HANDLE;
    }

    VkShaderModuleCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = (size_t)sz;
    ci.pCode = words;

    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult vr = vkCreateShaderModule(device, &ci, NULL, &mod);
    free(words);
    return (vr == VK_SUCCESS) ? mod : VK_NULL_HANDLE;
}

static void build_kernel_lut_2d(float out_lut[2u * TDC_EWA_LUT_ENTRIES])
{
    const double jinc3_zero = 3.2383154841662362;
    const double blur = 0.9812505837223707;
    const double radius = jinc3_zero * blur;

    /* Row 0: EWA Lanczos Sharp indexed by normalized d^2 in [0, 1] (zero sqrt in shader). */
    for (uint32_t i = 0u; i < TDC_EWA_LUT_ENTRIES; ++i) {
        double u = (double)i / (double)(TDC_EWA_LUT_ENTRIES - 1u);
        double d = sqrt(u) * radius;
        double x = d / blur;
        if (x >= jinc3_zero) {
            out_lut[i] = 0.0f;
        } else {
            double w = jinc_norm(x) * jinc_norm(x / jinc3_zero);
            out_lut[i] = (float)w;
        }
    }

    /* Row 1: Lanczos-3 indexed by |x| / 3.0 in [0, 1] (zero sin() in shader). */
    float *l3 = out_lut + TDC_EWA_LUT_ENTRIES;
    for (uint32_t i = 0u; i < TDC_EWA_LUT_ENTRIES; ++i) {
        double x = ((double)i / (double)(TDC_EWA_LUT_ENTRIES - 1u)) * 3.0;
        if (x < 1e-8) {
            l3[i] = 1.0f;
        } else if (x >= 3.0) {
            l3[i] = 0.0f;
        } else {
            double p = TDC_PI * x;
            l3[i] = (float)(sin(p) * sin(p / 3.0) / (p * p / 3.0));
        }
    }
}

static bool init_ewa_lut_texture(TdcVkRenderer *vk)
{
    build_kernel_lut_2d(vk->kernel_lut_2d);

    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R32_SFLOAT;
    ici.extent.width = TDC_EWA_LUT_ENTRIES;
    ici.extent.height = 2u;
    ici.extent.depth = 1u;
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(vk->device, &ici, NULL, &vk->lut_img.image) != VK_SUCCESS) {
        return false;
    }

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk->device, vk->lut_img.image, &req);
    int mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mtype < 0) {
        mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits, 0u);
    }
    if (mtype < 0) {
        return false;
    }

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)mtype;
    if (vkAllocateMemory(vk->device, &mai, NULL, &vk->lut_img.memory) != VK_SUCCESS
        || vkBindImageMemory(vk->device, vk->lut_img.image, vk->lut_img.memory, 0) != VK_SUCCESS) {
        return false;
    }

    VkImageViewCreateInfo ivci;
    memset(&ivci, 0, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = vk->lut_img.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_R32_SFLOAT;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(vk->device, &ivci, NULL, &vk->lut_img.view) != VK_SUCCESS) {
        return false;
    }

    VkDeviceSize lut_bytes = sizeof(vk->kernel_lut_2d);
    if (!ensure_staging_buf(vk, &vk->staging_up, lut_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false)) {
        return false;
    }
    memcpy(vk->staging_up.mapped, vk->kernel_lut_2d, (size_t)lut_bytes);

    vkResetFences(vk->device, 1u, &vk->fence);
    vkResetCommandBuffer(vk->cmd_bufs[0], 0);
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(vk->cmd_bufs[0], &bi) != VK_SUCCESS) {
        return false;
    }

    cmd_barrier_image(vk->cmd_bufs[0], vk->lut_img.image,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy region;
    memset(&region, 0, sizeof(region));
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1u;
    region.imageExtent.width = TDC_EWA_LUT_ENTRIES;
    region.imageExtent.height = 2u;
    region.imageExtent.depth = 1u;
    vkCmdCopyBufferToImage(vk->cmd_bufs[0], vk->staging_up.buffer, vk->lut_img.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);

    cmd_barrier_image(vk->cmd_bufs[0], vk->lut_img.image,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    if (vkEndCommandBuffer(vk->cmd_bufs[0]) != VK_SUCCESS) {
        return false;
    }

    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &vk->cmd_bufs[0];
    if (vkQueueSubmit(vk->gfx_queue, 1u, &si, vk->fence) != VK_SUCCESS) {
        return false;
    }
    return vkWaitForFences(vk->device, 1u, &vk->fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
}

static bool init_pipelines(TdcVkRenderer *vk)
{
    VkSamplerCreateInfo sci;
    memset(&sci, 0, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk->device, &sci, NULL, &vk->samp_nearest) != VK_SUCCESS) {
        return false;
    }
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(vk->device, &sci, NULL, &vk->samp_linear) != VK_SUCCESS) {
        return false;
    }

    vk->rp_rgba = create_render_pass(vk->device, VK_FORMAT_R8G8B8A8_UNORM,
                                     VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk->rp_bgra = create_render_pass(vk->device, VK_FORMAT_B8G8R8A8_UNORM,
                                     VK_ATTACHMENT_LOAD_OP_CLEAR,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk->rp_r8   = create_render_pass(vk->device, VK_FORMAT_R8_UNORM,
                                     VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vk->rp_rg8  = create_render_pass(vk->device, VK_FORMAT_R8G8_UNORM,
                                     VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (!vk->rp_rgba || !vk->rp_bgra || !vk->rp_r8 || !vk->rp_rg8) {
        return false;
    }

    VkDescriptorSetLayoutBinding b3[3];
    memset(b3, 0, sizeof(b3));
    for (uint32_t i = 0u; i < 3u; ++i) {
        b3[i].binding = i;
        b3[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b3[i].descriptorCount = 1u;
        b3[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dsl3;
    memset(&dsl3, 0, sizeof(dsl3));
    dsl3.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl3.bindingCount = 3u;
    dsl3.pBindings = b3;
    if (vkCreateDescriptorSetLayout(vk->device, &dsl3, NULL, &vk->dsl_3tex) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetLayoutCreateInfo dsl1 = dsl3;
    dsl1.bindingCount = 1u;
    if (vkCreateDescriptorSetLayout(vk->device, &dsl1, NULL, &vk->dsl_1tex) != VK_SUCCESS) {
        return false;
    }

    VkPushConstantRange pcr = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0u,
        .size = sizeof(TdcVkPushConstants),
    };
    VkPipelineLayoutCreateInfo plci;
    memset(&plci, 0, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u;
    plci.pSetLayouts = &vk->dsl_3tex;
    plci.pushConstantRangeCount = 1u;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(vk->device, &plci, NULL, &vk->pl_3tex) != VK_SUCCESS) {
        return false;
    }
    plci.pSetLayouts = &vk->dsl_1tex;
    if (vkCreatePipelineLayout(vk->device, &plci, NULL, &vk->pl_1tex) != VK_SUCCESS) {
        return false;
    }

    vk->pipe_color      = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_color, vk->pl_3tex, vk->rp_rgba, 0);
    vk->pipe_scale_rgba = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_scale, vk->pl_3tex, vk->rp_rgba, 0);
    vk->pipe_scale_bgra = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_scale, vk->pl_3tex, vk->rp_bgra, 0);
    vk->pipe_nv12_y     = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_nv12,  vk->pl_1tex, vk->rp_r8, 0);
    vk->pipe_nv12_uv    = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_nv12,  vk->pl_1tex, vk->rp_rg8, 0);
    if (!vk->pipe_color || !vk->pipe_scale_rgba || !vk->pipe_scale_bgra
        || !vk->pipe_nv12_y || !vk->pipe_nv12_uv) {
        return false;
    }

    /* Specialize once up front so zoom, noninteger scales and other
     * filters do not pay the register cost of the unrolled EWA kernels. */
    for (uint32_t i = 0; i < 2; ++i)
        vk->pipe_fixed_ewa[i] = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_scale,
                                                     vk->pl_3tex, vk->rp_bgra, i + 1);

    VkDescriptorPoolSize dps = {
        .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 48u,
    };
    VkDescriptorPoolCreateInfo dpci;
    memset(&dpci, 0, sizeof(dpci));
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 16u;
    dpci.poolSizeCount = 1u;
    dpci.pPoolSizes = &dps;
    if (vkCreateDescriptorPool(vk->device, &dpci, NULL, &vk->desc_pool) != VK_SUCCESS) {
        return false;
    }

    for (uint32_t s = 0u; s < TDC_VK_INFLIGHT_SLOTS; ++s) {
        VkDescriptorSetLayout layouts[5] = {
            vk->dsl_3tex, vk->dsl_3tex, vk->dsl_3tex, vk->dsl_3tex, vk->dsl_1tex
        };
        VkDescriptorSet sets[5] = {
            VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE
        };
        VkDescriptorSetAllocateInfo dsai;
        memset(&dsai, 0, sizeof(dsai));
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = vk->desc_pool;
        dsai.descriptorSetCount = 5u;
        dsai.pSetLayouts = layouts;
        if (vkAllocateDescriptorSets(vk->device, &dsai, sets) != VK_SUCCESS) {
            return false;
        }
        vk->ds_color[s]        = sets[0];
        vk->ds_scale_a[s]      = sets[1];
        vk->ds_scale_b[s]      = sets[2];
        vk->ds_prev_scale_b[s] = sets[3];
        vk->ds_nv12[s]         = sets[4];
    }

    return init_ewa_lut_texture(vk);
}

TdcVkRenderer *tdc_vk_renderer_create(const char *shader_dir,
                                      TdcVkCapabilities *out_caps)
{
    if (out_caps != NULL) {
        memset(out_caps, 0, sizeof(*out_caps));
    }

    TdcVkRenderer *vk = (TdcVkRenderer *)calloc(1u, sizeof(*vk));
    if (vk == NULL) {
        return NULL;
    }
    for (uint32_t i = 0u; i < TDC_VK_INFLIGHT_SLOTS; ++i) {
        vk->inflight[i].sync_fd = -1;
    }
    for (uint32_t i = 0u; i < TDC_VK_EXPORT_SLOTS; ++i) {
        vk->export_slots[i].dmabuf_fd = -1;
    }
    vk->export_pool = (TdcVkExportPool *)calloc(1u, sizeof(*vk->export_pool));
    if (vk->export_pool == NULL) {
        free(vk);
        return NULL;
    }
    atomic_init(&vk->export_pool->refs, 1u);
    for (uint32_t i = 0u; i < TDC_VK_EXPORT_SLOTS; ++i) {
        atomic_init(&vk->export_pool->leased[i], false);
        atomic_init(&vk->export_pool->gen[i], 0u);
    }
    tdc_ewa_lanczos_sharp_lut(vk->ewa_lut);

    VkApplicationInfo app_info;
    memset(&app_info, 0, sizeof(app_info));
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "TuxDroid Capture";
    app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.pEngineName = "TuxDroidCapture";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;

    if (vkCreateInstance(&ici, NULL, &vk->instance) != VK_SUCCESS) {
        free(vk);
        return NULL;
    }

    uint32_t pd_count = 0u;
    if (vkEnumeratePhysicalDevices(vk->instance, &pd_count, NULL) != VK_SUCCESS || pd_count == 0u) {
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }
    VkPhysicalDevice *pds = (VkPhysicalDevice *)calloc(pd_count, sizeof(*pds));
    if (pds == NULL || vkEnumeratePhysicalDevices(vk->instance, &pd_count, pds) != VK_SUCCESS) {
        free(pds);
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }

    int best_score = -1;
    uint32_t best_family = 0u;
    VkPhysicalDevice best_pd = VK_NULL_HANDLE;
    for (uint32_t i = 0u; i < pd_count; ++i) {
        uint32_t fam = 0u;
        int sc = score_physical_device(pds[i], &fam);
        if (sc > best_score) {
            best_score = sc;
            best_family = fam;
            best_pd = pds[i];
        }
    }
    free(pds);
    if (best_pd == VK_NULL_HANDLE) {
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }

    vk->phys_dev = best_pd;
    vk->gfx_queue_family = best_family;

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(best_pd, &props);
    vk->caps.available = true;
    vk->caps.is_hardware_gpu = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                                || props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    (void)snprintf(vk->caps.device_name, sizeof(vk->caps.device_name), "%s", props.deviceName);
    vk->caps.api_version = props.apiVersion;
    vk->caps.vendor_id = props.vendorID;
    vk->caps.device_id = props.deviceID;

    uint32_t ext_count = 0u;
    if (vkEnumerateDeviceExtensionProperties(best_pd, NULL, &ext_count, NULL) == VK_SUCCESS && ext_count > 0u) {
        VkExtensionProperties *exts = (VkExtensionProperties *)calloc(ext_count, sizeof(*exts));
        if (exts != NULL) {
            if (vkEnumerateDeviceExtensionProperties(best_pd, NULL, &ext_count, exts) == VK_SUCCESS) {
                vk->caps.ext_external_memory_fd =
                    has_device_ext(exts, ext_count, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
                vk->caps.ext_dmabuf =
                    has_device_ext(exts, ext_count, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
                vk->caps.ext_drm_format_modifier =
                    has_device_ext(exts, ext_count, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
                vk->caps.ext_external_fence_fd =
                    has_device_ext(exts, ext_count, VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME);
                vk->caps.ext_timeline_semaphore =
                    (props.apiVersion >= VK_API_VERSION_1_2)
                    || has_device_ext(exts, ext_count, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
            }
            free(exts);
        }
    }

    const char *enabled_exts[4];
    uint32_t enabled_ext_count = 0u;
    if (vk->caps.ext_external_memory_fd) {
        enabled_exts[enabled_ext_count++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
    }
    if (vk->caps.ext_dmabuf) {
        enabled_exts[enabled_ext_count++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    }
    if (vk->caps.ext_drm_format_modifier) {
        enabled_exts[enabled_ext_count++] = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;
    }
    if (vk->caps.ext_external_fence_fd) {
        enabled_exts[enabled_ext_count++] = VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME;
    }

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci;
    memset(&qci, 0, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = vk->gfx_queue_family;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &priority;

    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = enabled_ext_count;
    dci.ppEnabledExtensionNames = (enabled_ext_count > 0u) ? enabled_exts : NULL;

    if (vkCreateDevice(best_pd, &dci, NULL, &vk->device) != VK_SUCCESS) {
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }

    vkGetDeviceQueue(vk->device, vk->gfx_queue_family, 0u, &vk->gfx_queue);

    if (vk->caps.ext_external_memory_fd) {
        vk->pfn_get_mem_fd_props = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(
            vk->device, "vkGetMemoryFdPropertiesKHR");
        vk->pfn_get_mem_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(
            vk->device, "vkGetMemoryFdKHR");
    }
    if (vk->caps.ext_external_fence_fd) {
        vk->pfn_get_fence_fd = (PFN_vkGetFenceFdKHR)vkGetDeviceProcAddr(
            vk->device, "vkGetFenceFdKHR");
    }

    /* Probe exportable linear BGRA8 DMA-BUF support on this physical GPU. */
    if (vk->caps.is_hardware_gpu && vk->caps.ext_external_memory_fd
        && vk->caps.ext_dmabuf && vk->caps.ext_drm_format_modifier
        && vk->pfn_get_mem_fd != NULL) {
        VkPhysicalDeviceImageDrmFormatModifierInfoEXT lin_mod;
        memset(&lin_mod, 0, sizeof(lin_mod));
        lin_mod.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT;
        lin_mod.drmFormatModifier = TDC_DRM_FORMAT_MOD_LIN;
        lin_mod.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VkPhysicalDeviceExternalImageFormatInfo eifi;
        memset(&eifi, 0, sizeof(eifi));
        eifi.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
        eifi.pNext = &lin_mod;
        eifi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

        VkPhysicalDeviceImageFormatInfo2 ifi;
        memset(&ifi, 0, sizeof(ifi));
        ifi.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
        ifi.pNext = &eifi;
        ifi.format = VK_FORMAT_B8G8R8A8_UNORM;
        ifi.type = VK_IMAGE_TYPE_2D;
        ifi.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        ifi.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                  | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        VkExternalImageFormatProperties eifp;
        memset(&eifp, 0, sizeof(eifp));
        eifp.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
        VkImageFormatProperties2 ifp2;
        memset(&ifp2, 0, sizeof(ifp2));
        ifp2.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        ifp2.pNext = &eifp;
        if (vkGetPhysicalDeviceImageFormatProperties2(best_pd, &ifi, &ifp2) == VK_SUCCESS
            && (eifp.externalMemoryProperties.externalMemoryFeatures
                & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0u) {
            vk->can_export_dmabuf = true;
        }
    }

    /* Probe exportable SYNC_FD fence support for async GPU -> GTK4 presentation. */
    if (vk->caps.ext_external_fence_fd && vk->pfn_get_fence_fd != NULL) {
        VkPhysicalDeviceExternalFenceInfo efi;
        memset(&efi, 0, sizeof(efi));
        efi.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO;
        efi.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
        VkExternalFenceProperties efp;
        memset(&efp, 0, sizeof(efp));
        efp.sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES;
        vkGetPhysicalDeviceExternalFenceProperties(best_pd, &efi, &efp);
        if ((efp.externalFenceFeatures & VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT) != 0u) {
            VkExportFenceCreateInfo efci;
            memset(&efci, 0, sizeof(efci));
            efci.sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO;
            efci.handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
            VkFenceCreateInfo xfci;
            memset(&xfci, 0, sizeof(xfci));
            xfci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            xfci.pNext = &efci;
            if (vkCreateFence(vk->device, &xfci, NULL, &vk->export_fence) == VK_SUCCESS) {
                vk->can_export_sync_fd = true;
            }
        }
    }

    VkCommandPoolCreateInfo cpci;
    memset(&cpci, 0, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk->gfx_queue_family;
    if (vkCreateCommandPool(vk->device, &cpci, NULL, &vk->cmd_pool) != VK_SUCCESS) {
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }

    VkCommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = vk->cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = TDC_VK_INFLIGHT_SLOTS;
    if (vkAllocateCommandBuffers(vk->device, &cbai, vk->cmd_bufs) != VK_SUCCESS
        || vkAllocateCommandBuffers(vk->device, &cbai, vk->prev_bufs) != VK_SUCCESS) {
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }

    VkFenceCreateInfo fci;
    memset(&fci, 0, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(vk->device, &fci, NULL, &vk->fence) != VK_SUCCESS) {
        tdc_vk_renderer_destroy(vk);
        return NULL;
    }

    if (shader_dir != NULL && shader_dir[0] != '\0') {
        vk->vert_quad  = load_spv_module(vk->device, shader_dir, "quad.vert.spv");
        vk->frag_color = load_spv_module(vk->device, shader_dir, "color.frag.spv");
        vk->frag_scale = load_spv_module(vk->device, shader_dir, "scale.frag.spv");
        vk->frag_nv12  = load_spv_module(vk->device, shader_dir, "nv12_pack.frag.spv");
        if (vk->vert_quad != VK_NULL_HANDLE
            && vk->frag_color != VK_NULL_HANDLE
            && vk->frag_scale != VK_NULL_HANDLE
            && vk->frag_nv12 != VK_NULL_HANDLE) {
            vk->shaders_ready = init_pipelines(vk);
        }
    }

    if (out_caps != NULL) {
        *out_caps = vk->caps;
    }
    return vk;
}

static void update_desc_3tex(VkDevice dev,
                             VkDescriptorSet ds,
                             VkSampler s0, VkImageView v0,
                             VkSampler s1, VkImageView v1,
                             VkSampler s2, VkImageView v2)
{
    VkDescriptorImageInfo imgs[3] = {
        { .sampler = s0, .imageView = v0, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { .sampler = s1, .imageView = v1, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { .sampler = s2, .imageView = v2, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet writes[3];
    memset(writes, 0, sizeof(writes));
    for (uint32_t i = 0u; i < 3u; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = ds;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1u;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &imgs[i];
    }
    vkUpdateDescriptorSets(dev, 3u, writes, 0u, NULL);
}

static void update_desc_1tex(VkDevice dev, VkDescriptorSet ds, VkSampler s0, VkImageView v0)
{
    VkDescriptorImageInfo img = {
        .sampler = s0,
        .imageView = v0,
        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    VkWriteDescriptorSet w;
    memset(&w, 0, sizeof(w));
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = ds;
    w.dstBinding = 0u;
    w.descriptorCount = 1u;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &img;
    vkUpdateDescriptorSets(dev, 1u, &w, 0u, NULL);
}

static void destroy_export_slot(VkDevice dev, TdcVkExportSlot *slot)
{
    if (slot->dmabuf_fd >= 0) {
        close(slot->dmabuf_fd);
        slot->dmabuf_fd = -1;
    }
    destroy_image_res(dev, &slot->res);
    slot->offset = 0u;
    slot->stride = 0u;
}

static bool ensure_export_slot(TdcVkRenderer *vk,
                               uint32_t slot_idx,
                               uint32_t w,
                               uint32_t h)
{
    TdcVkExportSlot *slot = &vk->export_slots[slot_idx];
    if (slot->res.image != VK_NULL_HANDLE && slot->dmabuf_fd >= 0
        && slot->res.width == w && slot->res.height == h) {
        return true;
    }

    retire_all_inflight(vk);
    if (vk->gfx_queue != VK_NULL_HANDLE) {
        (void)vkQueueWaitIdle(vk->gfx_queue);
    }
    destroy_export_slot(vk->device, slot);

    uint64_t lin_mod = TDC_DRM_FORMAT_MOD_LIN;
    VkImageDrmFormatModifierListCreateInfoEXT mod_list;
    memset(&mod_list, 0, sizeof(mod_list));
    mod_list.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT;
    mod_list.drmFormatModifierCount = 1u;
    mod_list.pDrmFormatModifiers = &lin_mod;

    VkExternalMemoryImageCreateInfo ext_ci;
    memset(&ext_ci, 0, sizeof(ext_ci));
    ext_ci.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    ext_ci.pNext = &mod_list;
    ext_ci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext = &ext_ci;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_B8G8R8A8_UNORM;
    ici.extent.width = w;
    ici.extent.height = h;
    ici.extent.depth = 1u;
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
              | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(vk->device, &ici, NULL, &slot->res.image) != VK_SUCCESS) {
        return false;
    }

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk->device, slot->res.image, &req);
    int mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mtype < 0) {
        mtype = find_memory_type(vk->phys_dev, req.memoryTypeBits, 0u);
    }
    if (mtype < 0) {
        destroy_export_slot(vk->device, slot);
        return false;
    }

    VkMemoryDedicatedAllocateInfo ded;
    memset(&ded, 0, sizeof(ded));
    ded.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    ded.image = slot->res.image;

    VkExportMemoryAllocateInfo emai;
    memset(&emai, 0, sizeof(emai));
    emai.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    emai.pNext = &ded;
    emai.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &emai;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)mtype;

    if (vkAllocateMemory(vk->device, &mai, NULL, &slot->res.memory) != VK_SUCCESS
        || vkBindImageMemory(vk->device, slot->res.image, slot->res.memory, 0) != VK_SUCCESS) {
        destroy_export_slot(vk->device, slot);
        return false;
    }

    VkMemoryGetFdInfoKHR gfi;
    memset(&gfi, 0, sizeof(gfi));
    gfi.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    gfi.memory = slot->res.memory;
    gfi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    int fd = -1;
    if (vk->pfn_get_mem_fd(vk->device, &gfi, &fd) != VK_SUCCESS || fd < 0) {
        destroy_export_slot(vk->device, slot);
        return false;
    }
    set_cloexec(fd);
    slot->dmabuf_fd = fd;

    VkImageSubresource sub;
    memset(&sub, 0, sizeof(sub));
    sub.aspectMask = VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT;
    VkSubresourceLayout lay;
    memset(&lay, 0, sizeof(lay));
    vkGetImageSubresourceLayout(vk->device, slot->res.image, &sub, &lay);
    slot->offset = (uint32_t)lay.offset;
    slot->stride = (lay.rowPitch >= (VkDeviceSize)w * 4u) ? (uint32_t)lay.rowPitch : (w * 4u);

    VkImageViewCreateInfo ivci;
    memset(&ivci, 0, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = slot->res.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_B8G8R8A8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(vk->device, &ivci, NULL, &slot->res.view) != VK_SUCCESS) {
        destroy_export_slot(vk->device, slot);
        return false;
    }

    VkFramebufferCreateInfo fci;
    memset(&fci, 0, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fci.renderPass = vk->rp_bgra;
    fci.attachmentCount = 1u;
    fci.pAttachments = &slot->res.view;
    fci.width = w;
    fci.height = h;
    fci.layers = 1u;
    if (vkCreateFramebuffer(vk->device, &fci, NULL, &slot->res.fb) != VK_SUCCESS) {
        destroy_export_slot(vk->device, slot);
        return false;
    }

    slot->res.width = w;
    slot->res.height = h;
    slot->res.format = VK_FORMAT_B8G8R8A8_UNORM;
    slot->gen++;
    atomic_store_explicit(&vk->export_pool->gen[slot_idx], slot->gen, memory_order_release);
    return true;
}

static int pick_export_slot(TdcVkRenderer *vk, uint32_t w, uint32_t h)
{
    if (!vk->can_export_dmabuf || vk->export_pool == NULL) {
        return -1;
    }
    for (uint32_t tries = 0u; tries < TDC_VK_EXPORT_SLOTS; ++tries) {
        uint32_t idx = (vk->export_cursor + tries) % TDC_VK_EXPORT_SLOTS;
        if (!atomic_load_explicit(&vk->export_pool->leased[idx], memory_order_acquire)) {
            if (!ensure_export_slot(vk, idx, w, h)) {
                return -1;
            }
            vk->export_cursor = (idx + 1u) % TDC_VK_EXPORT_SLOTS;
            return (int)idx;
        }
    }
    return -1;
}

void tdc_vk_dmabuf_preview_release(void *release_ctx)
{
    TdcVkExportLease *lease = (TdcVkExportLease *)release_ctx;
    if (lease == NULL) {
        return;
    }
    if (lease->sync_fd >= 0) {
        close(lease->sync_fd);
        lease->sync_fd = -1;
    }
    if (lease->dmabuf_fd >= 0) {
        close(lease->dmabuf_fd);
        lease->dmabuf_fd = -1;
    }
    if (lease->pool != NULL) {
        if (lease->slot_idx < TDC_VK_EXPORT_SLOTS
            && atomic_load_explicit(&lease->pool->gen[lease->slot_idx], memory_order_acquire) == lease->gen) {
            atomic_store_explicit(&lease->pool->leased[lease->slot_idx], false, memory_order_release);
        }
        export_pool_unref(lease->pool);
        lease->pool = NULL;
    }
    free(lease);
}

static bool vk_import_nv12_dmabuf(TdcVkRenderer *vk,
                                  const TdcVkDmaBufInput *in,
                                  TdcVkImportedNv12 *out)
{
    memset(out, 0, sizeof(*out));
    if (!tdc_vk_renderer_can_import_dmabuf(vk) || in == NULL
        || in->plane_count != 2u || in->width < 2u || in->height < 2u
        || in->fds[0] < 0 || in->fds[1] < 0) {
        return false;
    }

    bool same_obj = (in->obj_indices[0] == in->obj_indices[1]);
    if (same_obj && in->modifiers[0] != in->modifiers[1]) {
        return false;
    }

    VkSubresourceLayout plane_layouts[2];
    memset(plane_layouts, 0, sizeof(plane_layouts));
    for (uint32_t p = 0u; p < 2u; ++p) {
        plane_layouts[p].offset = in->offsets[p];
        plane_layouts[p].rowPitch = in->pitches[p];
    }

    VkFormat view_fmts[2] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM };
    VkImageFormatListCreateInfo fmt_list;
    memset(&fmt_list, 0, sizeof(fmt_list));
    fmt_list.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
    fmt_list.viewFormatCount = 2u;
    fmt_list.pViewFormats = view_fmts;

    VkImageDrmFormatModifierExplicitCreateInfoEXT mod_ci;
    memset(&mod_ci, 0, sizeof(mod_ci));
    mod_ci.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT;
    mod_ci.pNext = &fmt_list;
    mod_ci.drmFormatModifier = in->modifiers[0];
    mod_ci.drmFormatModifierPlaneCount = 2u;
    mod_ci.pPlaneLayouts = plane_layouts;

    VkExternalMemoryImageCreateInfo ext_ci;
    memset(&ext_ci, 0, sizeof(ext_ci));
    ext_ci.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    ext_ci.pNext = &mod_ci;
    ext_ci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext = &ext_ci;
    ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT
              | (same_obj ? 0u : VK_IMAGE_CREATE_DISJOINT_BIT);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    ici.extent.width = in->width;
    ici.extent.height = in->height;
    ici.extent.depth = 1u;
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(vk->device, &ici, NULL, &out->image) != VK_SUCCESS) {
        return false;
    }

    if (same_obj) {
        int dup_fd = dup_cloexec(in->fds[0]);
        if (dup_fd < 0) {
            destroy_imported_nv12(vk->device, out);
            return false;
        }
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(vk->device, out->image, &req);

        VkMemoryFdPropertiesKHR fdp;
        memset(&fdp, 0, sizeof(fdp));
        fdp.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
        if (vk->pfn_get_mem_fd_props(vk->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                                     dup_fd, &fdp) != VK_SUCCESS) {
            close(dup_fd);
            destroy_imported_nv12(vk->device, out);
            return false;
        }
        uint32_t valid_bits = req.memoryTypeBits & fdp.memoryTypeBits;
        int mtype = find_memory_type(vk->phys_dev, valid_bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mtype < 0) {
            mtype = find_memory_type(vk->phys_dev, valid_bits, 0u);
        }
        if (mtype < 0) {
            close(dup_fd);
            destroy_imported_nv12(vk->device, out);
            return false;
        }

        VkDeviceSize alloc_sz = req.size;
        off_t real_sz = lseek(dup_fd, 0, SEEK_END);
        if (real_sz > 0 && (VkDeviceSize)real_sz > alloc_sz) {
            alloc_sz = (VkDeviceSize)real_sz;
        }
        if (in->obj_sizes[0] > alloc_sz) {
            alloc_sz = in->obj_sizes[0];
        }

        VkMemoryDedicatedAllocateInfo ded;
        memset(&ded, 0, sizeof(ded));
        ded.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        ded.image = out->image;

        VkImportMemoryFdInfoKHR imp;
        memset(&imp, 0, sizeof(imp));
        imp.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
        imp.pNext = &ded;
        imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        imp.fd = dup_fd;

        VkMemoryAllocateInfo mai;
        memset(&mai, 0, sizeof(mai));
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.pNext = &imp;
        mai.allocationSize = alloc_sz;
        mai.memoryTypeIndex = (uint32_t)mtype;

        if (vkAllocateMemory(vk->device, &mai, NULL, &out->memory[0]) != VK_SUCCESS) {
            close(dup_fd);
            destroy_imported_nv12(vk->device, out);
            return false;
        }
        if (vkBindImageMemory(vk->device, out->image, out->memory[0], 0u) != VK_SUCCESS) {
            destroy_imported_nv12(vk->device, out);
            return false;
        }
    } else {
        const VkImageAspectFlagBits aspects[2] = {
            VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT,
            VK_IMAGE_ASPECT_MEMORY_PLANE_1_BIT_EXT,
        };
        VkBindImagePlaneMemoryInfo plane_binds[2];
        VkBindImageMemoryInfo binds[2];
        memset(plane_binds, 0, sizeof(plane_binds));
        memset(binds, 0, sizeof(binds));

        for (uint32_t p = 0u; p < 2u; ++p) {
            int dup_fd = dup_cloexec(in->fds[p]);
            if (dup_fd < 0) {
                destroy_imported_nv12(vk->device, out);
                return false;
            }
            VkImagePlaneMemoryRequirementsInfo pmri;
            memset(&pmri, 0, sizeof(pmri));
            pmri.sType = VK_STRUCTURE_TYPE_IMAGE_PLANE_MEMORY_REQUIREMENTS_INFO;
            pmri.planeAspect = aspects[p];

            VkImageMemoryRequirementsInfo2 imri;
            memset(&imri, 0, sizeof(imri));
            imri.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
            imri.pNext = &pmri;
            imri.image = out->image;

            VkMemoryRequirements2 req2;
            memset(&req2, 0, sizeof(req2));
            req2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
            vkGetImageMemoryRequirements2(vk->device, &imri, &req2);

            VkMemoryFdPropertiesKHR fdp;
            memset(&fdp, 0, sizeof(fdp));
            fdp.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
            if (vk->pfn_get_mem_fd_props(vk->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                                         dup_fd, &fdp) != VK_SUCCESS) {
                close(dup_fd);
                destroy_imported_nv12(vk->device, out);
                return false;
            }
            uint32_t valid_bits = req2.memoryRequirements.memoryTypeBits & fdp.memoryTypeBits;
            int mtype = find_memory_type(vk->phys_dev, valid_bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (mtype < 0) {
                mtype = find_memory_type(vk->phys_dev, valid_bits, 0u);
            }
            if (mtype < 0) {
                close(dup_fd);
                destroy_imported_nv12(vk->device, out);
                return false;
            }

            VkDeviceSize alloc_sz = req2.memoryRequirements.size;
            off_t real_sz = lseek(dup_fd, 0, SEEK_END);
            if (real_sz > 0 && (VkDeviceSize)real_sz > alloc_sz) {
                alloc_sz = (VkDeviceSize)real_sz;
            }
            if (in->obj_sizes[p] > alloc_sz) {
                alloc_sz = in->obj_sizes[p];
            }

            VkImportMemoryFdInfoKHR imp;
            memset(&imp, 0, sizeof(imp));
            imp.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
            imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
            imp.fd = dup_fd;

            VkMemoryAllocateInfo mai;
            memset(&mai, 0, sizeof(mai));
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.pNext = &imp;
            mai.allocationSize = alloc_sz;
            mai.memoryTypeIndex = (uint32_t)mtype;
            if (vkAllocateMemory(vk->device, &mai, NULL, &out->memory[p]) != VK_SUCCESS) {
                close(dup_fd);
                destroy_imported_nv12(vk->device, out);
                return false;
            }
            plane_binds[p].sType = VK_STRUCTURE_TYPE_BIND_IMAGE_PLANE_MEMORY_INFO;
            plane_binds[p].planeAspect = aspects[p];
            binds[p].sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
            binds[p].pNext = &plane_binds[p];
            binds[p].image = out->image;
            binds[p].memory = out->memory[p];
            binds[p].memoryOffset = 0u;
        }
        if (vkBindImageMemory2(vk->device, 2u, binds) != VK_SUCCESS) {
            destroy_imported_nv12(vk->device, out);
            return false;
        }
    }

    VkImageViewCreateInfo ivci;
    memset(&ivci, 0, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = out->image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_R8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(vk->device, &ivci, NULL, &out->view_y) != VK_SUCCESS) {
        destroy_imported_nv12(vk->device, out);
        return false;
    }

    ivci.format = VK_FORMAT_R8G8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_PLANE_1_BIT;
    if (vkCreateImageView(vk->device, &ivci, NULL, &out->view_uv) != VK_SUCCESS) {
        destroy_imported_nv12(vk->device, out);
        return false;
    }

    return true;
}

static void record_scale_pass(TdcVkRenderer *vk,
                              VkCommandBuffer cmd,
                              uint32_t slot_f,
                              const TdcCompositionRects *rects,
                              TdcScaler scaler,
                              double sx,
                              double sy,
                              uint32_t ow,
                              uint32_t oh,
                              uint32_t dst_w,
                              uint32_t dst_h,
                              TdcVkImageRes *img_lanczos_h,
                              TdcVkImageRes *img_dst_bgra,
                              VkDescriptorSet ds_scale_b)
{
    VkRenderPassBeginInfo rpbi;
    VkViewport dst_vp = {
        .x = (float)(rects->destination.x * (double)dst_w),
        .y = (float)(rects->destination.y * (double)dst_h),
        .width = (float)(rects->destination.width * (double)dst_w),
        .height = (float)(rects->destination.height * (double)dst_h),
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    VkRect2D dst_sc = { {0, 0}, {dst_w, dst_h} };
    VkClearValue clear_black = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } };

    /* Fractional crop or letterbox origins need the general filter. */
    double x = rects->source.x * ow;
    double y = rects->source.y * oh;
    bool aligned = x == floor(x) && y == floor(y)
                   && dst_vp.x == floorf(dst_vp.x) && dst_vp.y == floorf(dst_vp.y);
    /* Nothing to resample when every output pixel is one source pixel. */
    if (aligned && sx == 1.0 && sy == 1.0)
        scaler = TDC_SCALER_NEAREST;

    if (scaler == TDC_SCALER_LANCZOS_3) {
        TdcVkPushConstants pc_h = {
            .axis   = { 1.0f, 0.0f, (float)fmax(1.0, sx), 0.0f },
            .region = { (float)rects->source.x, 0.0f, (float)rects->source.width, 1.0f },
        };
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_rgba;
        rpbi.framebuffer = img_lanczos_h->fb;
        rpbi.renderArea.extent = (VkExtent2D){ dst_w, oh };
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport h_vp = { 0.0f, 0.0f, (float)dst_w, (float)oh, 0.0f, 1.0f };
        VkRect2D h_sc = { {0, 0}, {dst_w, oh} };
        vkCmdSetViewport(cmd, 0u, 1u, &h_vp);
        vkCmdSetScissor(cmd, 0u, 1u, &h_sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_scale_rgba);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_3tex, 0u, 1u, &vk->ds_scale_a[slot_f], 0u, NULL);
        vkCmdPushConstants(cmd, vk->pl_3tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_h), &pc_h);
        vkCmdDraw(cmd, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(cmd);

        TdcVkPushConstants pc_v = {
            .axis   = { 0.0f, 1.0f, (float)fmax(1.0, sy), 0.0f },
            .region = { 0.0f, (float)rects->source.y, 1.0f, (float)rects->source.height },
        };
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_bgra;
        rpbi.framebuffer = img_dst_bgra->fb;
        rpbi.renderArea.extent = (VkExtent2D){ dst_w, dst_h };
        rpbi.clearValueCount = 1u;
        rpbi.pClearValues = &clear_black;
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        vkCmdSetViewport(cmd, 0u, 1u, &dst_vp);
        vkCmdSetScissor(cmd, 0u, 1u, &dst_sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_scale_bgra);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_3tex, 0u, 1u, &ds_scale_b, 0u, NULL);
        vkCmdPushConstants(cmd, vk->pl_3tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_v), &pc_v);
        vkCmdDraw(cmd, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(cmd);
    } else {
        float mode = 2.0f;
        if (scaler == TDC_SCALER_EWA_LANCZOS_SHARP) mode = 1.0f;
        else if (scaler == TDC_SCALER_NEAREST)      mode = 3.0f;

        VkPipeline pipeline = vk->pipe_scale_bgra;
        if (aligned && scaler == TDC_SCALER_EWA_LANCZOS_SHARP && sx == sy) {
            unsigned grid = sx == 1.5 ? 1u : sx == 2.0 ? 2u : 0u;
            if (grid && vk->pipe_fixed_ewa[grid - 1])
                pipeline = vk->pipe_fixed_ewa[grid - 1];
        }
        TdcVkPushConstants pc_s = {
            .axis   = { (float)fmax(1.0, sx), (float)fmax(1.0, sy), 0.0f, mode },
            .region = {
                (float)rects->source.x, (float)rects->source.y,
                (float)rects->source.width, (float)rects->source.height
            },
        };
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_bgra;
        rpbi.framebuffer = img_dst_bgra->fb;
        rpbi.renderArea.extent = (VkExtent2D){ dst_w, dst_h };
        rpbi.clearValueCount = 1u;
        rpbi.pClearValues = &clear_black;
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        vkCmdSetViewport(cmd, 0u, 1u, &dst_vp);
        vkCmdSetScissor(cmd, 0u, 1u, &dst_sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_3tex, 0u, 1u, &vk->ds_scale_a[slot_f], 0u, NULL);
        vkCmdPushConstants(cmd, vk->pl_3tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_s), &pc_s);
        vkCmdDraw(cmd, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(cmd);
    }
}

/* Copies the finished camera canvas into the exported preview image. */
static void record_preview_copy(VkCommandBuffer cmd, VkImage from, VkImage to,
                                uint32_t w, uint32_t h)
{
    cmd_barrier_image(cmd, from,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
    cmd_barrier_image(cmd, to,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy region;
    memset(&region, 0, sizeof(region));
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1u;
    region.dstSubresource = region.srcSubresource;
    region.extent = (VkExtent3D){ w, h, 1u };
    vkCmdCopyImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
}

/* Queues the preview batch without waiting for it. *out_sync_fd signals when
 * it is done, or is -1 if it already is. The in-flight slot keeps a copy so
 * the command buffer is not reused early. False if nothing was queued. */
static bool submit_preview(TdcVkRenderer *vk, uint32_t slot_f, int *out_sync_fd)
{
    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &vk->prev_bufs[slot_f];
    vkResetFences(vk->device, 1u, &vk->export_fence);
    if (vkQueueSubmit(vk->gfx_queue, 1u, &si, vk->export_fence) != VK_SUCCESS) {
        return false;
    }

    VkFenceGetFdInfoKHR info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR;
    info.fence = vk->export_fence;
    info.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
    int fd = -1;
    if (vk->pfn_get_fence_fd(vk->device, &info, &fd) != VK_SUCCESS) {
        (void)vkWaitForFences(vk->device, 1u, &vk->export_fence, VK_TRUE, UINT64_MAX);
        return true;
    }
    if (fd < 0) {
        return true;
    }
    set_cloexec(fd);
    int own = dup_cloexec(fd);
    if (own < 0) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        (void)poll(&pfd, 1u, 2000);
        close(fd);
        return true;
    }
    vk->inflight[slot_f].sync_fd = own;
    vk->inflight_cursor = (slot_f + 1u) % TDC_VK_INFLIGHT_SLOTS;
    *out_sync_fd = fd;
    return true;
}

bool tdc_vk_renderer_can_import_dmabuf(const TdcVkRenderer *vk)
{
    return vk != NULL && vk->shaders_ready && vk->caps.is_hardware_gpu
        && vk->caps.ext_external_memory_fd && vk->caps.ext_dmabuf
        && vk->caps.ext_drm_format_modifier && vk->pfn_get_mem_fd_props != NULL;
}

bool tdc_vk_renderer_can_export_dmabuf(const TdcVkRenderer *vk)
{
    return vk != NULL && vk->shaders_ready && vk->can_export_dmabuf;
}

bool tdc_vk_renderer_compose_ex(TdcVkRenderer *vk, const TdcVkComposeRequest *req)
{
    if (vk == NULL || !vk->shaders_ready || req == NULL || req->comp == NULL) {
        return false;
    }

    bool use_dmabuf_in = (req->dmabuf_src != NULL);
    uint32_t sw = 0u, sh = 0u;
    bool is_nv12 = true;
    size_t y_bytes = 0u, uv_bytes = 0u, min_src = 0u;
    uint32_t cw = 0u, ch = 0u;

    if (use_dmabuf_in) {
        sw = req->dmabuf_src->width;
        sh = req->dmabuf_src->height;
        if (sw < 2u || sh < 2u || !tdc_vk_renderer_can_import_dmabuf(vk)) {
            return false;
        }
        is_nv12 = true;
    } else {
        if (req->cpu_src == NULL || req->cpu_src->data == NULL
            || req->cpu_src->width < 2u || req->cpu_src->height < 2u) {
            return false;
        }
        if (req->cpu_src->format != TDC_DIAG_VIDEO_NV12
            && req->cpu_src->format != TDC_DIAG_VIDEO_I420) {
            return false;
        }
        sw = req->cpu_src->width;
        sh = req->cpu_src->height;
        cw = (sw + 1u) / 2u;
        ch = (sh + 1u) / 2u;
        y_bytes = (size_t)sw * (size_t)sh;
        uv_bytes = (size_t)cw * (size_t)ch * 2u;
        min_src = y_bytes + uv_bytes;
        if (req->cpu_src->size < min_src) {
            return false;
        }
        is_nv12 = (req->cpu_src->format == TDC_DIAG_VIDEO_NV12);
    }

    bool want_out_bgra = (req->out_bgra != NULL && req->out_width >= 2u && req->out_height >= 2u);
    bool want_out_nv12 = (req->out_nv12 != NULL && req->out_width >= 2u && req->out_height >= 2u);
    bool want_prev_dmabuf = (req->prev_dmabuf_out != NULL && req->prev_width >= 2u && req->prev_height >= 2u);
    bool want_prev_cpu = (!want_prev_dmabuf && req->prev_bgra != NULL
                          && req->prev_width >= 2u && req->prev_height >= 2u);
    bool want_prev = want_prev_dmabuf || want_prev_cpu;

    if (!want_out_bgra && !want_out_nv12 && !want_prev) {
        if (req->hw_release_fn != NULL) {
            req->hw_release_fn(req->hw_release_ud);
        }
        return true;
    }
    if (want_prev_dmabuf && !vk->can_export_dmabuf) {
        return false;
    }

    uint32_t out_w = (req->out_width >= 2u) ? req->out_width : req->prev_width;
    uint32_t out_h = (req->out_height >= 2u) ? req->out_height : req->prev_height;
    size_t bgra_bytes = want_out_bgra ? ((size_t)out_w * (size_t)out_h * 4u) : 0u;
    size_t prev_bytes = want_prev_cpu ? ((size_t)req->prev_width * (size_t)req->prev_height * 4u) : 0u;
    size_t nv12_y_bytes = want_out_nv12 ? ((size_t)out_w * (size_t)out_h) : 0u;
    size_t nv12_uv_bytes = want_out_nv12 ? ((size_t)(out_w / 2u) * (size_t)(out_h / 2u) * 2u) : 0u;
    size_t nv12_total = nv12_y_bytes + nv12_uv_bytes;

    if (want_out_bgra && req->out_bgra_cap < bgra_bytes) {
        return false;
    }
    if (want_out_nv12 && req->out_nv12_cap < nv12_total) {
        return false;
    }
    if (want_prev_cpu && req->prev_bgra_cap < prev_bytes) {
        return false;
    }

    /* Share the single output scale pass directly into the exported DMA-BUF
     * target whenever preview and output match size & scaler! */
    bool share_export_with_output = want_prev_dmabuf && req->prev_same_as_output
                                    && !want_out_bgra
                                    && req->prev_width == out_w && req->prev_height == out_h;
    bool need_output_scale = want_out_bgra || want_out_nv12;
    /* The camera picture must not wait for the preview. Finish it first and
     * compose or copy the preview in a second batch. */
    bool preview_later = want_prev_dmabuf && need_output_scale
                         && vk->can_export_sync_fd && vk->export_fence != VK_NULL_HANDLE;
    bool copy_preview = preview_later && share_export_with_output;
    if (copy_preview) {
        share_export_with_output = false;
    }
    TdcVkOutputImages *output = &vk->outputs[req->secondary_output ? 1 : 0];
    bool need_separate_prev = want_prev && !share_export_with_output && !copy_preview;

    TdcCompositionRects rects;
    if (tdc_composition_rects(req->comp, (TdcSize){sw, sh},
                              (TdcSize){out_w, out_h}, &rects) != TDC_OK) {
        return false;
    }
    uint32_t ow = rects.oriented_source_size.width;
    uint32_t oh = rects.oriented_source_size.height;

    double sx = 1.0, sy = 1.0;
    TdcScalerSelection ssel;
    memset(&ssel, 0, sizeof(ssel));
    ssel.effective = TDC_SCALER_BILINEAR;
    if (need_output_scale || share_export_with_output) {
        double dst_px_w = fmax(1.0, rects.destination.width * (double)out_w);
        double dst_px_h = fmax(1.0, rects.destination.height * (double)out_h);
        double src_crop_w = fmax(1.0, rects.source.width * (double)ow);
        double src_crop_h = fmax(1.0, rects.source.height * (double)oh);
        sx = src_crop_w / dst_px_w;
        sy = src_crop_h / dst_px_h;
        if (tdc_composition_select_scaler(req->comp, req->primary_target,
                                          fmax(sx, sy), false, &ssel) != TDC_OK) {
            ssel.effective = TDC_SCALER_BILINEAR;
        }
    }

    TdcCompositionRects prev_rects;
    TdcScalerSelection prev_ssel;
    memset(&prev_ssel, 0, sizeof(prev_ssel));
    prev_ssel.effective = TDC_SCALER_BILINEAR;
    double psx = 1.0, psy = 1.0;
    if (need_separate_prev) {
        if (tdc_composition_rects(req->comp, (TdcSize){sw, sh},
                                  (TdcSize){req->prev_width, req->prev_height},
                                  &prev_rects) != TDC_OK) {
            return false;
        }
        double pdw = fmax(1.0, prev_rects.destination.width * (double)req->prev_width);
        double pdh = fmax(1.0, prev_rects.destination.height * (double)req->prev_height);
        double psw = fmax(1.0, prev_rects.source.width * (double)ow);
        double psh = fmax(1.0, prev_rects.source.height * (double)oh);
        psx = psw / pdw;
        psy = psh / pdh;
        if (tdc_composition_select_scaler(req->comp, TDC_COMPOSITION_PREVIEW,
                                          fmax(psx, psy), false, &prev_ssel) != TDC_OK) {
            prev_ssel.effective = TDC_SCALER_BILINEAR;
        }
    }

    /* Select current double-buffered in-flight slot and retire its old work first. */
    uint32_t slot_f = vk->inflight_cursor;
    retire_inflight(vk, slot_f);

    /* CPU upload path shares staging_up/img_y/img_u across submissions; ensure
     * any prior async frame has finished reading them before overwriting. */
    if (!use_dmabuf_in) {
        retire_inflight(vk, (slot_f + 1u) % TDC_VK_INFLIGHT_SLOTS);
    }

    /* Pick an idle exportable linear BGRA DMA-BUF slot if preview export requested. */
    int export_idx = -1;
    if (want_prev_dmabuf) {
        export_idx = pick_export_slot(vk, req->prev_width, req->prev_height);
        if (export_idx < 0) {
            return false;
        }
    }

    /* Ensure all required persistent GPU images & staging buffers exist. */
    if (!use_dmabuf_in) {
        VkFormat u_fmt = is_nv12 ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8_UNORM;
        if (!ensure_image_2d(vk, &vk->img_y, sw, sh, VK_FORMAT_R8_UNORM,
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_NULL_HANDLE)
            || !ensure_image_2d(vk, &vk->img_u, cw, ch, u_fmt,
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_NULL_HANDLE)
            || !ensure_image_2d(vk, &vk->img_v, is_nv12 ? 2u : cw, is_nv12 ? 2u : ch, VK_FORMAT_R8_UNORM,
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_NULL_HANDLE)) {
            return false;
        }
    }

    if (!ensure_image_2d(vk, &vk->img_oriented, ow, oh, VK_FORMAT_R8G8B8A8_UNORM,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, vk->rp_rgba)) {
        return false;
    }

    if (need_output_scale && !share_export_with_output) {
        if (!ensure_image_2d(vk, &output->img_bgra_out, out_w, out_h, VK_FORMAT_B8G8R8A8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                 | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_bgra)) {
            return false;
        }
    }
    if ((need_output_scale || share_export_with_output) && ssel.effective == TDC_SCALER_LANCZOS_3) {
        if (!ensure_image_2d(vk, &output->img_lanczos_h, out_w, oh, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, vk->rp_rgba)) {
            return false;
        }
    }

    if (need_separate_prev) {
        if (want_prev_cpu) {
            if (!ensure_image_2d(vk, &vk->img_prev_bgra, req->prev_width, req->prev_height,
                                 VK_FORMAT_B8G8R8A8_UNORM,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                     | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_bgra)) {
                return false;
            }
        }
        if (prev_ssel.effective == TDC_SCALER_LANCZOS_3) {
            if (!ensure_image_2d(vk, &vk->img_prev_lanczos_h, req->prev_width, oh,
                                 VK_FORMAT_R8G8B8A8_UNORM,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, vk->rp_rgba)) {
                return false;
            }
        }
    }

    if (want_out_nv12) {
        if (!ensure_image_2d(vk, &output->img_nv12_y, out_w, out_h, VK_FORMAT_R8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_r8)
            || !ensure_image_2d(vk, &output->img_nv12_uv, out_w / 2u, out_h / 2u, VK_FORMAT_R8G8_UNORM,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_rg8)) {
            return false;
        }
    }

    VkDeviceSize down_needed = bgra_bytes + nv12_total + prev_bytes;
    bool need_cpu_readback = (down_needed > 0u);
    if (!use_dmabuf_in) {
        if (!ensure_staging_buf(vk, &vk->staging_up, min_src, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false)) {
            return false;
        }
    }
    if (need_cpu_readback) {
        if (!ensure_staging_buf(vk, &vk->staging_down, down_needed, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) {
            return false;
        }
    }

    /* Import VA-API NV12 DMA-BUF zero-copy if requested. */
    TdcVkImportedNv12 imported;
    memset(&imported, 0, sizeof(imported));
    if (use_dmabuf_in) {
        if (!vk_import_nv12_dmabuf(vk, req->dmabuf_src, &imported)) {
            return false;
        }
    } else {
        memcpy(vk->staging_up.mapped, req->cpu_src->data, min_src);
    }

    TdcVkImageRes *out_target = share_export_with_output
                                    ? &vk->export_slots[export_idx].res
                                    : &output->img_bgra_out;
    TdcVkImageRes *prev_target = want_prev_dmabuf
                                     ? &vk->export_slots[export_idx].res
                                     : &vk->img_prev_bgra;

    /* Update per-slot descriptor sets. */
    if (use_dmabuf_in) {
        update_desc_3tex(vk->device, vk->ds_color[slot_f],
                         vk->samp_nearest, imported.view_y,
                         vk->samp_nearest, imported.view_uv,
                         vk->samp_nearest, imported.view_uv);
    } else {
        update_desc_3tex(vk->device, vk->ds_color[slot_f],
                         vk->samp_nearest, vk->img_y.view,
                         vk->samp_nearest, vk->img_u.view,
                         vk->samp_nearest, is_nv12 ? vk->img_u.view : vk->img_v.view);
    }
    update_desc_3tex(vk->device, vk->ds_scale_a[slot_f],
                     vk->samp_nearest, vk->img_oriented.view,
                     vk->samp_linear,  vk->img_oriented.view,
                     vk->samp_linear,  vk->lut_img.view);
    if ((need_output_scale || share_export_with_output) && ssel.effective == TDC_SCALER_LANCZOS_3) {
        update_desc_3tex(vk->device, vk->ds_scale_b[slot_f],
                         vk->samp_nearest, output->img_lanczos_h.view,
                         vk->samp_linear,  output->img_lanczos_h.view,
                         vk->samp_linear,  vk->lut_img.view);
    }
    if (need_separate_prev && prev_ssel.effective == TDC_SCALER_LANCZOS_3) {
        update_desc_3tex(vk->device, vk->ds_prev_scale_b[slot_f],
                         vk->samp_nearest, vk->img_prev_lanczos_h.view,
                         vk->samp_linear,  vk->img_prev_lanczos_h.view,
                         vk->samp_linear,  vk->lut_img.view);
    }
    if (want_out_nv12) {
        update_desc_1tex(vk->device, vk->ds_nv12[slot_f], vk->samp_linear, out_target->view);
    }

    VkCommandBuffer cmd = vk->cmd_bufs[slot_f];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) {
        destroy_imported_nv12(vk->device, &imported);
        return false;
    }

    if (use_dmabuf_in) {
        /* Acquire external VA-API DMA-BUF image while preserving decoded pixels. */
        cmd_barrier_image_qf(cmd, imported.image,
                             VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             0, VK_ACCESS_SHADER_READ_BIT,
                             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_QUEUE_FAMILY_EXTERNAL, vk->gfx_queue_family);
    } else {
        cmd_barrier_image(cmd, vk->img_y.image,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          0, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        cmd_barrier_image(cmd, vk->img_u.image,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          0, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (!is_nv12) {
            cmd_barrier_image(cmd, vk->img_v.image,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              0, VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        }

        VkBufferImageCopy cpy;
        memset(&cpy, 0, sizeof(cpy));
        cpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        cpy.imageSubresource.layerCount = 1u;
        cpy.bufferOffset = 0u;
        cpy.imageExtent = (VkExtent3D){ sw, sh, 1u };
        vkCmdCopyBufferToImage(cmd, vk->staging_up.buffer, vk->img_y.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &cpy);

        cpy.bufferOffset = y_bytes;
        cpy.imageExtent = (VkExtent3D){ cw, ch, 1u };
        vkCmdCopyBufferToImage(cmd, vk->staging_up.buffer, vk->img_u.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &cpy);

        if (!is_nv12) {
            cpy.bufferOffset = y_bytes + (size_t)cw * (size_t)ch;
            cpy.imageExtent = (VkExtent3D){ cw, ch, 1u };
            vkCmdCopyBufferToImage(cmd, vk->staging_up.buffer, vk->img_v.image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &cpy);
        }

        cmd_barrier_image(cmd, vk->img_y.image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        cmd_barrier_image(cmd, vk->img_u.image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        if (!is_nv12) {
            cmd_barrier_image(cmd, vk->img_v.image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    }

    /* PASS 1: color.frag.spv (YUV BT.709 + rotate + mirror -> img_oriented) */
    int rot_idx = 0;
    if (rects.rotation == TDC_ROTATION_90)  rot_idx = 1;
    if (rects.rotation == TDC_ROTATION_180) rot_idx = 2;
    if (rects.rotation == TDC_ROTATION_270) rot_idx = 3;
    int flags = rot_idx | (rects.mirror ? 4 : 0);

    TdcVkPushConstants pc_color = {
        .axis   = { 0.0f, 1.0f, is_nv12 ? 1.0f : 0.0f, (float)flags },
        .region = { 0.0f, 0.0f, 1.0f, 1.0f },
    };

    VkRenderPassBeginInfo rpbi;
    memset(&rpbi, 0, sizeof(rpbi));
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = vk->rp_rgba;
    rpbi.framebuffer = vk->img_oriented.fb;
    rpbi.renderArea.extent = (VkExtent2D){ ow, oh };
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp = { 0.0f, 0.0f, (float)ow, (float)oh, 0.0f, 1.0f };
    VkRect2D sc = { {0, 0}, {ow, oh} };
    vkCmdSetViewport(cmd, 0u, 1u, &vp);
    vkCmdSetScissor(cmd, 0u, 1u, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_color);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            vk->pl_3tex, 0u, 1u, &vk->ds_color[slot_f], 0u, NULL);
    vkCmdPushConstants(cmd, vk->pl_3tex,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0u, sizeof(pc_color), &pc_color);
    vkCmdDraw(cmd, 4u, 1u, 0u, 0u);
    vkCmdEndRenderPass(cmd);

    /* PASS 2a: Output scale -> out_target (may be export slot directly when shared!) */
    if (need_output_scale || share_export_with_output) {
        record_scale_pass(vk, cmd, slot_f, &rects, ssel.effective, sx, sy, ow, oh,
                          out_w, out_h,
                          &output->img_lanczos_h, out_target, vk->ds_scale_b[slot_f]);
    }

    /* PASS 2b (optional): Separate preview scale -> prev_target */
    VkCommandBuffer prev_cmd = cmd;
    if (preview_later) {
        prev_cmd = vk->prev_bufs[slot_f];
        vkResetCommandBuffer(prev_cmd, 0);
        if (vkBeginCommandBuffer(prev_cmd, &bi) != VK_SUCCESS) {
            destroy_imported_nv12(vk->device, &imported);
            return false;
        }
    }
    if (copy_preview) {
        record_preview_copy(prev_cmd, output->img_bgra_out.image, prev_target->image, out_w, out_h);
    } else if (need_separate_prev) {
        record_scale_pass(vk, prev_cmd, slot_f, &prev_rects, prev_ssel.effective, psx, psy, ow, oh,
                          req->prev_width, req->prev_height,
                          &vk->img_prev_lanczos_h, prev_target, vk->ds_prev_scale_b[slot_f]);
    }

    /* PASS 3 (optional): nv12_pack.frag.spv -> GPU BT.709 NV12 Y & UV planes */
    if (want_out_nv12) {
        TdcVkPushConstants pc_y = { .axis = {0.0f, 0.0f, 0.0f, 0.0f}, .region = {0.0f, 0.0f, 1.0f, 1.0f} };
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_r8;
        rpbi.framebuffer = output->img_nv12_y.fb;
        rpbi.renderArea.extent = (VkExtent2D){ out_w, out_h };
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport y_vp = { 0.0f, 0.0f, (float)out_w, (float)out_h, 0.0f, 1.0f };
        VkRect2D y_sc = { {0, 0}, {out_w, out_h} };
        vkCmdSetViewport(cmd, 0u, 1u, &y_vp);
        vkCmdSetScissor(cmd, 0u, 1u, &y_sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_nv12_y);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_1tex, 0u, 1u, &vk->ds_nv12[slot_f], 0u, NULL);
        vkCmdPushConstants(cmd, vk->pl_1tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_y), &pc_y);
        vkCmdDraw(cmd, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(cmd);

        TdcVkPushConstants pc_uv = { .axis = {1.0f, 0.0f, 0.0f, 0.0f}, .region = {0.0f, 0.0f, 1.0f, 1.0f} };
        uint32_t uvw = out_w / 2u;
        uint32_t uvh = out_h / 2u;
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_rg8;
        rpbi.framebuffer = output->img_nv12_uv.fb;
        rpbi.renderArea.extent = (VkExtent2D){ uvw, uvh };
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport uv_vp = { 0.0f, 0.0f, (float)uvw, (float)uvh, 0.0f, 1.0f };
        VkRect2D uv_sc = { {0, 0}, {uvw, uvh} };
        vkCmdSetViewport(cmd, 0u, 1u, &uv_vp);
        vkCmdSetScissor(cmd, 0u, 1u, &uv_sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_nv12_uv);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_1tex, 0u, 1u, &vk->ds_nv12[slot_f], 0u, NULL);
        vkCmdPushConstants(cmd, vk->pl_1tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_uv), &pc_uv);
        vkCmdDraw(cmd, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(cmd);
    }

    /* Release exported DMA-BUF preview image to external queue (GTK4/Wayland). */
    if (want_prev_dmabuf && export_idx >= 0) {
        cmd_barrier_image_qf(prev_cmd, vk->export_slots[export_idx].res.image,
                             copy_preview ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                                          : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_IMAGE_LAYOUT_GENERAL,
                             copy_preview ? VK_ACCESS_TRANSFER_WRITE_BIT
                                          : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                             0,
                             copy_preview ? VK_PIPELINE_STAGE_TRANSFER_BIT
                                          : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                                                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             vk->gfx_queue_family, VK_QUEUE_FAMILY_EXTERNAL);
    }
    if (preview_later && vkEndCommandBuffer(prev_cmd) != VK_SUCCESS) {
        destroy_imported_nv12(vk->device, &imported);
        return false;
    }

    /* Readback copies into persistent cached host-visible staging_down buffer. */
    VkDeviceSize down_off = 0u;
    VkDeviceSize bgra_off = 0u;
    VkDeviceSize prev_off = 0u;
    VkDeviceSize nv12_off = 0u;

    if (want_out_bgra) {
        cmd_barrier_image(cmd, output->img_bgra_out.image,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT);
        bgra_off = down_off;
        VkBufferImageCopy rcpy;
        memset(&rcpy, 0, sizeof(rcpy));
        rcpy.bufferOffset = bgra_off;
        rcpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rcpy.imageSubresource.layerCount = 1u;
        rcpy.imageExtent = (VkExtent3D){ out_w, out_h, 1u };
        vkCmdCopyImageToBuffer(cmd, output->img_bgra_out.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);
        down_off += bgra_bytes;
    }

    if (want_prev_cpu) {
        cmd_barrier_image(cmd, vk->img_prev_bgra.image,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT);
        prev_off = down_off;
        VkBufferImageCopy rcpy;
        memset(&rcpy, 0, sizeof(rcpy));
        rcpy.bufferOffset = prev_off;
        rcpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rcpy.imageSubresource.layerCount = 1u;
        rcpy.imageExtent = (VkExtent3D){ req->prev_width, req->prev_height, 1u };
        vkCmdCopyImageToBuffer(cmd, vk->img_prev_bgra.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);
        down_off += prev_bytes;
    }

    if (want_out_nv12) {
        nv12_off = down_off;
        VkBufferImageCopy rcpy;
        memset(&rcpy, 0, sizeof(rcpy));
        rcpy.bufferOffset = nv12_off;
        rcpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rcpy.imageSubresource.layerCount = 1u;
        rcpy.imageExtent = (VkExtent3D){ out_w, out_h, 1u };
        vkCmdCopyImageToBuffer(cmd, output->img_nv12_y.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);

        rcpy.bufferOffset = nv12_off + nv12_y_bytes;
        rcpy.imageExtent = (VkExtent3D){ out_w / 2u, out_h / 2u, 1u };
        vkCmdCopyImageToBuffer(cmd, output->img_nv12_uv.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);
    }

    if (need_cpu_readback) {
        /* A fence orders the copies but does not make them visible to the CPU. */
        VkMemoryBarrier host;
        memset(&host, 0, sizeof(host));
        host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0u, 1u, &host, 0u, NULL, 0u, NULL);
    }

    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        destroy_imported_nv12(vk->device, &imported);
        return false;
    }

    /* Pre-allocate the export lease + dup'd DMA-BUF FD BEFORE vkQueueSubmit()
     * so we can never fail after transferring req->hw_release_ud ownership. */
    TdcVkExportLease *pre_lease = NULL;
    if (want_prev_dmabuf && export_idx >= 0) {
        TdcVkExportSlot *es = &vk->export_slots[export_idx];
        int dup_dma = dup_cloexec(es->dmabuf_fd);
        if (dup_dma >= 0) {
            pre_lease = (TdcVkExportLease *)calloc(1u, sizeof(*pre_lease));
            if (pre_lease == NULL) {
                close(dup_dma);
            } else {
                pre_lease->dmabuf_fd = dup_dma;
                pre_lease->sync_fd = -1;
            }
        }
        if (pre_lease == NULL) {
            destroy_imported_nv12(vk->device, &imported);
            return false;
        }
    }

    bool do_async_sync_fd = (!need_cpu_readback && want_prev_dmabuf
                             && vk->can_export_sync_fd && vk->export_fence != VK_NULL_HANDLE);
    VkFence submit_fence = do_async_sync_fd ? vk->export_fence : vk->fence;
    vkResetFences(vk->device, 1u, &submit_fence);

    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &cmd;
    if (vkQueueSubmit(vk->gfx_queue, 1u, &si, submit_fence) != VK_SUCCESS) {
        if (pre_lease != NULL) {
            if (pre_lease->dmabuf_fd >= 0) close(pre_lease->dmabuf_fd);
            free(pre_lease);
        }
        destroy_imported_nv12(vk->device, &imported);
        return false;
    }

    int gtk_sync_fd = -1;
    if (do_async_sync_fd) {
        VkFenceGetFdInfoKHR fgfi;
        memset(&fgfi, 0, sizeof(fgfi));
        fgfi.sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR;
        fgfi.fence = vk->export_fence;
        fgfi.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
        int raw_sync_fd = -1;
        if (vk->pfn_get_fence_fd(vk->device, &fgfi, &raw_sync_fd) == VK_SUCCESS) {
            if (raw_sync_fd >= 0) {
                set_cloexec(raw_sync_fd);
                int internal_fd = dup_cloexec(raw_sync_fd);
                if (internal_fd >= 0) {
                    gtk_sync_fd = raw_sync_fd;
                    vk->inflight[slot_f].sync_fd = internal_fd;
                    vk->inflight[slot_f].imported = imported;
                    vk->inflight[slot_f].hw_release_fn = req->hw_release_fn;
                    vk->inflight[slot_f].hw_release_ud = req->hw_release_ud;
                    vk->inflight_cursor = (slot_f + 1u) % TDC_VK_INFLIGHT_SLOTS;
                } else {
                    /* Could not dup: wait synchronously on raw_sync_fd and retire now. */
                    struct pollfd pfd = { .fd = raw_sync_fd, .events = POLLIN, .revents = 0 };
                    (void)poll(&pfd, 1u, 2000);
                    close(raw_sync_fd);
                    destroy_imported_nv12(vk->device, &imported);
                    if (req->hw_release_fn != NULL) {
                        req->hw_release_fn(req->hw_release_ud);
                    }
                }
            } else {
                /* Already signaled by GPU: retire imported frame right now. */
                destroy_imported_nv12(vk->device, &imported);
                if (req->hw_release_fn != NULL) {
                    req->hw_release_fn(req->hw_release_ud);
                }
            }
        } else {
            /* Fence fd export failed: fall back to synchronous wait. */
            (void)vkWaitForFences(vk->device, 1u, &submit_fence, VK_TRUE, UINT64_MAX);
            destroy_imported_nv12(vk->device, &imported);
            if (req->hw_release_fn != NULL) {
                req->hw_release_fn(req->hw_release_ud);
            }
        }
    } else {
        if (vkWaitForFences(vk->device, 1u, &submit_fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
            if (pre_lease != NULL) {
                if (pre_lease->dmabuf_fd >= 0) close(pre_lease->dmabuf_fd);
                free(pre_lease);
            }
            destroy_imported_nv12(vk->device, &imported);
            return false;
        }
        destroy_imported_nv12(vk->device, &imported);
        if (req->hw_release_fn != NULL) {
            req->hw_release_fn(req->hw_release_ud);
        }
    }

    if (need_cpu_readback) {
        if (!vk->staging_down.coherent) {
            VkMappedMemoryRange mr;
            memset(&mr, 0, sizeof(mr));
            mr.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            mr.memory = vk->staging_down.memory;
            mr.offset = 0u;
            mr.size = VK_WHOLE_SIZE;
            vkInvalidateMappedMemoryRanges(vk->device, 1u, &mr);
        }
        const uint8_t *mapped = (const uint8_t *)vk->staging_down.mapped;
        if (want_out_bgra) {
            memcpy(req->out_bgra, mapped + bgra_off, bgra_bytes);
        }
        if (want_prev_cpu) {
            memcpy(req->prev_bgra, mapped + prev_off, prev_bytes);
        }
        if (want_out_nv12) {
            memcpy(req->out_nv12, mapped + nv12_off, nv12_total);
        }
    }

    /* Queued only now, because it slows the camera batch and its copy down. */
    if (preview_later && !submit_preview(vk, slot_f, &gtk_sync_fd)) {
        /* The camera picture is good. Skip this preview. */
        close(pre_lease->dmabuf_fd);
        free(pre_lease);
        pre_lease = NULL;
    }

    if (pre_lease != NULL && export_idx >= 0) {
        TdcVkExportSlot *es = &vk->export_slots[export_idx];
        atomic_fetch_add_explicit(&vk->export_pool->refs, 1u, memory_order_relaxed);
        atomic_store_explicit(&vk->export_pool->leased[export_idx], true, memory_order_release);
        pre_lease->pool = vk->export_pool;
        pre_lease->slot_idx = (uint32_t)export_idx;
        pre_lease->gen = es->gen;
        pre_lease->sync_fd = gtk_sync_fd;

        req->prev_dmabuf_out->width = es->res.width;
        req->prev_dmabuf_out->height = es->res.height;
        req->prev_dmabuf_out->drm_fourcc = TDC_DRM_FORMAT_ARGB8888;
        req->prev_dmabuf_out->drm_modifier = TDC_DRM_FORMAT_MOD_LIN;
        req->prev_dmabuf_out->dmabuf_fd = pre_lease->dmabuf_fd;
        req->prev_dmabuf_out->offset = es->offset;
        req->prev_dmabuf_out->stride = es->stride;
        req->prev_dmabuf_out->acquire_sync_fd = gtk_sync_fd;
        req->prev_dmabuf_out->release_ctx = pre_lease;
    }

    return true;
}

bool tdc_vk_renderer_compose(TdcVkRenderer *vk,
                             const TdcCpuSourceFrame *src,
                             const TdcComposition *comp,
                             TdcCompositionTarget target,
                             uint32_t out_width,
                             uint32_t out_height,
                             uint8_t *out_bgra,
                             size_t out_bgra_cap,
                             uint8_t *out_nv12,
                             size_t out_nv12_cap)
{
    TdcVkComposeRequest req;
    memset(&req, 0, sizeof(req));
    req.cpu_src = src;
    req.comp = comp;
    req.primary_target = target;
    req.out_width = out_width;
    req.out_height = out_height;
    req.out_bgra = out_bgra;
    req.out_bgra_cap = out_bgra_cap;
    req.out_nv12 = out_nv12;
    req.out_nv12_cap = out_nv12_cap;
    return tdc_vk_renderer_compose_ex(vk, &req);
}

bool tdc_vk_renderer_compose_dual(TdcVkRenderer *vk,
                                  const TdcCpuSourceFrame *src,
                                  const TdcComposition *comp,
                                  uint32_t out_width,
                                  uint32_t out_height,
                                  uint8_t *out_bgra,
                                  size_t out_bgra_cap,
                                  uint8_t *out_nv12,
                                  size_t out_nv12_cap,
                                  uint32_t prev_width,
                                  uint32_t prev_height,
                                  uint8_t *prev_bgra,
                                  size_t prev_bgra_cap)
{
    TdcVkComposeRequest req;
    memset(&req, 0, sizeof(req));
    req.cpu_src = src;
    req.comp = comp;
    req.primary_target = TDC_COMPOSITION_OUTPUT;
    req.out_width = out_width;
    req.out_height = out_height;
    req.out_bgra = out_bgra;
    req.out_bgra_cap = out_bgra_cap;
    req.out_nv12 = out_nv12;
    req.out_nv12_cap = out_nv12_cap;
    req.prev_width = prev_width;
    req.prev_height = prev_height;
    req.prev_bgra = prev_bgra;
    req.prev_bgra_cap = prev_bgra_cap;
    return tdc_vk_renderer_compose_ex(vk, &req);
}

void tdc_vk_renderer_destroy(TdcVkRenderer *vk)
{
    if (vk == NULL) {
        return;
    }
    if (vk->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(vk->device);
        retire_all_inflight(vk);

        for (uint32_t i = 0u; i < TDC_VK_EXPORT_SLOTS; ++i) {
            destroy_export_slot(vk->device, &vk->export_slots[i]);
        }

        destroy_buf_res(vk->device, &vk->staging_up);
        destroy_buf_res(vk->device, &vk->staging_down);
        destroy_image_res(vk->device, &vk->lut_img);
        destroy_image_res(vk->device, &vk->img_y);
        destroy_image_res(vk->device, &vk->img_u);
        destroy_image_res(vk->device, &vk->img_v);
        destroy_image_res(vk->device, &vk->img_oriented);
        for (unsigned i = 0; i < 2; ++i) {
            TdcVkOutputImages *output = &vk->outputs[i];
            destroy_image_res(vk->device, &output->img_lanczos_h);
            destroy_image_res(vk->device, &output->img_bgra_out);
            destroy_image_res(vk->device, &output->img_nv12_y);
            destroy_image_res(vk->device, &output->img_nv12_uv);
        }
        destroy_image_res(vk->device, &vk->img_prev_lanczos_h);
        destroy_image_res(vk->device, &vk->img_prev_bgra);

        if (vk->desc_pool != VK_NULL_HANDLE)       vkDestroyDescriptorPool(vk->device, vk->desc_pool, NULL);
        if (vk->pipe_color != VK_NULL_HANDLE)      vkDestroyPipeline(vk->device, vk->pipe_color, NULL);
        if (vk->pipe_scale_rgba != VK_NULL_HANDLE) vkDestroyPipeline(vk->device, vk->pipe_scale_rgba, NULL);
        for (unsigned i = 0; i < 2; ++i)
            if (vk->pipe_fixed_ewa[i])
                vkDestroyPipeline(vk->device, vk->pipe_fixed_ewa[i], NULL);
        if (vk->pipe_scale_bgra != VK_NULL_HANDLE) vkDestroyPipeline(vk->device, vk->pipe_scale_bgra, NULL);
        if (vk->pipe_nv12_y != VK_NULL_HANDLE)     vkDestroyPipeline(vk->device, vk->pipe_nv12_y, NULL);
        if (vk->pipe_nv12_uv != VK_NULL_HANDLE)    vkDestroyPipeline(vk->device, vk->pipe_nv12_uv, NULL);
        if (vk->pl_3tex != VK_NULL_HANDLE)         vkDestroyPipelineLayout(vk->device, vk->pl_3tex, NULL);
        if (vk->pl_1tex != VK_NULL_HANDLE)         vkDestroyPipelineLayout(vk->device, vk->pl_1tex, NULL);
        if (vk->dsl_3tex != VK_NULL_HANDLE)        vkDestroyDescriptorSetLayout(vk->device, vk->dsl_3tex, NULL);
        if (vk->dsl_1tex != VK_NULL_HANDLE)        vkDestroyDescriptorSetLayout(vk->device, vk->dsl_1tex, NULL);
        if (vk->rp_rgba != VK_NULL_HANDLE)         vkDestroyRenderPass(vk->device, vk->rp_rgba, NULL);
        if (vk->rp_bgra != VK_NULL_HANDLE)         vkDestroyRenderPass(vk->device, vk->rp_bgra, NULL);
        if (vk->rp_r8 != VK_NULL_HANDLE)           vkDestroyRenderPass(vk->device, vk->rp_r8, NULL);
        if (vk->rp_rg8 != VK_NULL_HANDLE)          vkDestroyRenderPass(vk->device, vk->rp_rg8, NULL);
        if (vk->samp_nearest != VK_NULL_HANDLE)    vkDestroySampler(vk->device, vk->samp_nearest, NULL);
        if (vk->samp_linear != VK_NULL_HANDLE)     vkDestroySampler(vk->device, vk->samp_linear, NULL);

        if (vk->vert_quad != VK_NULL_HANDLE)    vkDestroyShaderModule(vk->device, vk->vert_quad, NULL);
        if (vk->frag_color != VK_NULL_HANDLE)   vkDestroyShaderModule(vk->device, vk->frag_color, NULL);
        if (vk->frag_scale != VK_NULL_HANDLE)   vkDestroyShaderModule(vk->device, vk->frag_scale, NULL);
        if (vk->frag_nv12 != VK_NULL_HANDLE)    vkDestroyShaderModule(vk->device, vk->frag_nv12, NULL);
        if (vk->export_fence != VK_NULL_HANDLE) vkDestroyFence(vk->device, vk->export_fence, NULL);
        if (vk->fence != VK_NULL_HANDLE)        vkDestroyFence(vk->device, vk->fence, NULL);
        if (vk->cmd_pool != VK_NULL_HANDLE)     vkDestroyCommandPool(vk->device, vk->cmd_pool, NULL);
        vkDestroyDevice(vk->device, NULL);
    }
    if (vk->instance != VK_NULL_HANDLE) {
        vkDestroyInstance(vk->instance, NULL);
    }
    export_pool_unref(vk->export_pool);
    free(vk);
}

const TdcVkCapabilities *tdc_vk_renderer_caps(const TdcVkRenderer *vk)
{
    return (vk != NULL) ? &vk->caps : NULL;
}

bool tdc_vk_renderer_shaders_ready(const TdcVkRenderer *vk)
{
    return vk != NULL && vk->shaders_ready;
}
