#define _GNU_SOURCE

#include "vk_renderer.h"

#include <vulkan/vulkan.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TDC_PI 3.14159265358979323846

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

typedef struct TdcVkBufRes {
    VkBuffer       buffer;
    VkDeviceMemory memory;
    void          *mapped;
    VkDeviceSize   size;
    bool           coherent;
} TdcVkBufRes;

struct TdcVkRenderer {
    TdcVkCapabilities caps;
    VkInstance        instance;
    VkPhysicalDevice  phys_dev;
    VkDevice          device;
    uint32_t          gfx_queue_family;
    VkQueue           gfx_queue;
    VkCommandPool     cmd_pool;
    VkCommandBuffer   cmd_buf;
    VkFence           fence;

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
    VkPipeline            pipe_nv12_y;
    VkPipeline            pipe_nv12_uv;
    VkDescriptorPool      desc_pool;
    VkDescriptorSet       ds_color;
    VkDescriptorSet       ds_scale_a;
    VkDescriptorSet       ds_scale_b;
    VkDescriptorSet       ds_prev_scale_b;
    VkDescriptorSet       ds_nv12;

    /* Static 2048x1 R32F EWA kernel LUT */
    TdcVkImageRes         lut_img;
    float                 ewa_lut[TDC_EWA_LUT_ENTRIES];

    /* Cached dynamic resolution resources (recreated only on dimension/format change) */
    TdcDiagVideoFormat    src_fmt_cached;
    TdcVkImageRes         img_y;
    TdcVkImageRes         img_u;
    TdcVkImageRes         img_v;
    TdcVkImageRes         img_oriented;
    TdcVkImageRes         img_lanczos_h;
    TdcVkImageRes         img_bgra_out;
    TdcVkImageRes         img_prev_lanczos_h;
    TdcVkImageRes         img_prev_bgra;
    TdcVkImageRes         img_nv12_y;
    TdcVkImageRes         img_nv12_uv;

    TdcVkBufRes           staging_up;
    TdcVkBufRes           staging_down;
};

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

static void cmd_barrier_image(VkCommandBuffer cmd,
                              VkImage img,
                              VkImageLayout old_layout,
                              VkImageLayout new_layout,
                              VkAccessFlags src_access,
                              VkAccessFlags dst_access,
                              VkPipelineStageFlags src_stage,
                              VkPipelineStageFlags dst_stage)
{
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = old_layout;
    b.newLayout = new_layout;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1u;
    b.subresourceRange.layerCount = 1u;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1u, &b);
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

    VkSubpassDependency dep;
    memset(&dep, 0, sizeof(dep));
    dep.srcSubpass = 0u;
    dep.dstSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rpci;
    memset(&rpci, 0, sizeof(rpci));
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1u;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 1u;
    rpci.pDependencies = &dep;

    VkRenderPass rp = VK_NULL_HANDLE;
    return (vkCreateRenderPass(dev, &rpci, NULL, &rp) == VK_SUCCESS) ? rp : VK_NULL_HANDLE;
}

static VkPipeline create_quad_pipeline(VkDevice dev,
                                       VkShaderModule vert,
                                       VkShaderModule frag,
                                       VkPipelineLayout layout,
                                       VkRenderPass rp)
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

static bool init_ewa_lut_texture(TdcVkRenderer *vk)
{
    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_1D;
    ici.format = VK_FORMAT_R32_SFLOAT;
    ici.extent.width = TDC_EWA_LUT_ENTRIES;
    ici.extent.height = 1u;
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
    ivci.viewType = VK_IMAGE_VIEW_TYPE_1D;
    ivci.format = VK_FORMAT_R32_SFLOAT;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(vk->device, &ivci, NULL, &vk->lut_img.view) != VK_SUCCESS) {
        return false;
    }

    VkDeviceSize lut_bytes = sizeof(vk->ewa_lut);
    if (!ensure_staging_buf(vk, &vk->staging_up, lut_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false)) {
        return false;
    }
    memcpy(vk->staging_up.mapped, vk->ewa_lut, (size_t)lut_bytes);

    vkResetFences(vk->device, 1u, &vk->fence);
    vkResetCommandBuffer(vk->cmd_buf, 0);
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(vk->cmd_buf, &bi) != VK_SUCCESS) {
        return false;
    }

    cmd_barrier_image(vk->cmd_buf, vk->lut_img.image,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy region;
    memset(&region, 0, sizeof(region));
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1u;
    region.imageExtent.width = TDC_EWA_LUT_ENTRIES;
    region.imageExtent.height = 1u;
    region.imageExtent.depth = 1u;
    vkCmdCopyBufferToImage(vk->cmd_buf, vk->staging_up.buffer, vk->lut_img.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);

    cmd_barrier_image(vk->cmd_buf, vk->lut_img.image,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    if (vkEndCommandBuffer(vk->cmd_buf) != VK_SUCCESS) {
        return false;
    }

    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &vk->cmd_buf;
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

    vk->pipe_color      = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_color, vk->pl_3tex, vk->rp_rgba);
    vk->pipe_scale_rgba = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_scale, vk->pl_3tex, vk->rp_rgba);
    vk->pipe_scale_bgra = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_scale, vk->pl_3tex, vk->rp_bgra);
    vk->pipe_nv12_y     = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_nv12,  vk->pl_1tex, vk->rp_r8);
    vk->pipe_nv12_uv    = create_quad_pipeline(vk->device, vk->vert_quad, vk->frag_nv12,  vk->pl_1tex, vk->rp_rg8);
    if (!vk->pipe_color || !vk->pipe_scale_rgba || !vk->pipe_scale_bgra
        || !vk->pipe_nv12_y || !vk->pipe_nv12_uv) {
        return false;
    }

    VkDescriptorPoolSize dps = {
        .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 24u,
    };
    VkDescriptorPoolCreateInfo dpci;
    memset(&dpci, 0, sizeof(dpci));
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 10u;
    dpci.poolSizeCount = 1u;
    dpci.pPoolSizes = &dps;
    if (vkCreateDescriptorPool(vk->device, &dpci, NULL, &vk->desc_pool) != VK_SUCCESS) {
        return false;
    }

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
    vk->ds_color        = sets[0];
    vk->ds_scale_a      = sets[1];
    vk->ds_scale_b      = sets[2];
    vk->ds_prev_scale_b = sets[3];
    vk->ds_nv12         = sets[4];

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
    cbai.commandBufferCount = 1u;
    if (vkAllocateCommandBuffers(vk->device, &cbai, &vk->cmd_buf) != VK_SUCCESS) {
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

static void record_scale_pass(TdcVkRenderer *vk,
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
    (void)ow;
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
        vkCmdBeginRenderPass(vk->cmd_buf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport h_vp = { 0.0f, 0.0f, (float)dst_w, (float)oh, 0.0f, 1.0f };
        VkRect2D h_sc = { {0, 0}, {dst_w, oh} };
        vkCmdSetViewport(vk->cmd_buf, 0u, 1u, &h_vp);
        vkCmdSetScissor(vk->cmd_buf, 0u, 1u, &h_sc);
        vkCmdBindPipeline(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_scale_rgba);
        vkCmdBindDescriptorSets(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_3tex, 0u, 1u, &vk->ds_scale_a, 0u, NULL);
        vkCmdPushConstants(vk->cmd_buf, vk->pl_3tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_h), &pc_h);
        vkCmdDraw(vk->cmd_buf, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(vk->cmd_buf);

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
        vkCmdBeginRenderPass(vk->cmd_buf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        vkCmdSetViewport(vk->cmd_buf, 0u, 1u, &dst_vp);
        vkCmdSetScissor(vk->cmd_buf, 0u, 1u, &dst_sc);
        vkCmdBindPipeline(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_scale_bgra);
        vkCmdBindDescriptorSets(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_3tex, 0u, 1u, &ds_scale_b, 0u, NULL);
        vkCmdPushConstants(vk->cmd_buf, vk->pl_3tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_v), &pc_v);
        vkCmdDraw(vk->cmd_buf, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(vk->cmd_buf);
    } else {
        float mode = 2.0f;
        if (scaler == TDC_SCALER_EWA_LANCZOS_SHARP) mode = 1.0f;
        else if (scaler == TDC_SCALER_NEAREST)      mode = 3.0f;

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
        vkCmdBeginRenderPass(vk->cmd_buf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        vkCmdSetViewport(vk->cmd_buf, 0u, 1u, &dst_vp);
        vkCmdSetScissor(vk->cmd_buf, 0u, 1u, &dst_sc);
        vkCmdBindPipeline(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_scale_bgra);
        vkCmdBindDescriptorSets(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_3tex, 0u, 1u, &vk->ds_scale_a, 0u, NULL);
        vkCmdPushConstants(vk->cmd_buf, vk->pl_3tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_s), &pc_s);
        vkCmdDraw(vk->cmd_buf, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(vk->cmd_buf);
    }
}

static bool compose_internal(TdcVkRenderer *vk,
                             const TdcCpuSourceFrame *src,
                             const TdcComposition *comp,
                             TdcCompositionTarget primary_target,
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
    if (vk == NULL || !vk->shaders_ready || src == NULL || src->data == NULL
        || comp == NULL || src->width < 2u || src->height < 2u
        || out_width < 2u || out_height < 2u) {
        return false;
    }
    if (src->format != TDC_DIAG_VIDEO_NV12 && src->format != TDC_DIAG_VIDEO_I420) {
        return false;
    }

    uint32_t sw = src->width;
    uint32_t sh = src->height;
    uint32_t cw = (sw + 1u) / 2u;
    uint32_t ch = (sh + 1u) / 2u;
    size_t y_bytes = (size_t)sw * (size_t)sh;
    size_t uv_bytes = (size_t)cw * (size_t)ch * 2u;
    size_t min_src = y_bytes + uv_bytes;
    if (src->size < min_src) {
        return false;
    }

    bool do_prev = (prev_bgra != NULL && prev_width >= 2u && prev_height >= 2u);
    size_t bgra_bytes = (size_t)out_width * (size_t)out_height * 4u;
    size_t prev_bytes = do_prev ? ((size_t)prev_width * (size_t)prev_height * 4u) : 0u;
    size_t nv12_y_bytes = (size_t)out_width * (size_t)out_height;
    size_t nv12_uv_bytes = (size_t)(out_width / 2u) * (size_t)(out_height / 2u) * 2u;
    size_t nv12_total = nv12_y_bytes + nv12_uv_bytes;
    if (out_bgra != NULL && out_bgra_cap < bgra_bytes) {
        return false;
    }
    if (out_nv12 != NULL && out_nv12_cap < nv12_total) {
        return false;
    }
    if (do_prev && prev_bgra_cap < prev_bytes) {
        return false;
    }

    TdcCompositionRects rects;
    if (tdc_composition_rects(comp, (TdcSize){sw, sh}, (TdcSize){out_width, out_height}, &rects) != TDC_OK) {
        return false;
    }

    uint32_t ow = rects.oriented_source_size.width;
    uint32_t oh = rects.oriented_source_size.height;

    double dst_px_w = fmax(1.0, rects.destination.width * (double)out_width);
    double dst_px_h = fmax(1.0, rects.destination.height * (double)out_height);
    double src_crop_w = fmax(1.0, rects.source.width * (double)ow);
    double src_crop_h = fmax(1.0, rects.source.height * (double)oh);
    double sx = src_crop_w / dst_px_w;
    double sy = src_crop_h / dst_px_h;
    double max_downscale = fmax(sx, sy);

    TdcScalerSelection ssel;
    if (tdc_composition_select_scaler(comp, primary_target, max_downscale, false, &ssel) != TDC_OK) {
        ssel.effective = TDC_SCALER_BILINEAR;
    }

    TdcCompositionRects prev_rects;
    TdcScalerSelection prev_ssel;
    double psx = 1.0, psy = 1.0;
    if (do_prev) {
        if (tdc_composition_rects(comp, (TdcSize){sw, sh},
                                  (TdcSize){prev_width, prev_height}, &prev_rects) != TDC_OK) {
            return false;
        }
        double pdw = fmax(1.0, prev_rects.destination.width * (double)prev_width);
        double pdh = fmax(1.0, prev_rects.destination.height * (double)prev_height);
        double psw = fmax(1.0, prev_rects.source.width * (double)ow);
        double psh = fmax(1.0, prev_rects.source.height * (double)oh);
        psx = psw / pdw;
        psy = psh / pdh;
        if (tdc_composition_select_scaler(comp, TDC_COMPOSITION_PREVIEW,
                                          fmax(psx, psy), false, &prev_ssel) != TDC_OK) {
            prev_ssel.effective = TDC_SCALER_BILINEAR;
        }
    }

    bool is_nv12 = (src->format == TDC_DIAG_VIDEO_NV12);
    VkFormat u_fmt = is_nv12 ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8_UNORM;

    if (!ensure_image_2d(vk, &vk->img_y, sw, sh, VK_FORMAT_R8_UNORM,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_NULL_HANDLE)
        || !ensure_image_2d(vk, &vk->img_u, cw, ch, u_fmt,
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_NULL_HANDLE)
        || !ensure_image_2d(vk, &vk->img_v, is_nv12 ? 2u : cw, is_nv12 ? 2u : ch, VK_FORMAT_R8_UNORM,
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_NULL_HANDLE)
        || !ensure_image_2d(vk, &vk->img_oriented, ow, oh, VK_FORMAT_R8G8B8A8_UNORM,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, vk->rp_rgba)
        || !ensure_image_2d(vk, &vk->img_bgra_out, out_width, out_height, VK_FORMAT_B8G8R8A8_UNORM,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_bgra)) {
        return false;
    }

    if (ssel.effective == TDC_SCALER_LANCZOS_3) {
        if (!ensure_image_2d(vk, &vk->img_lanczos_h, out_width, oh, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, vk->rp_rgba)) {
            return false;
        }
    }

    if (do_prev) {
        if (!ensure_image_2d(vk, &vk->img_prev_bgra, prev_width, prev_height, VK_FORMAT_B8G8R8A8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                 | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_bgra)) {
            return false;
        }
        if (prev_ssel.effective == TDC_SCALER_LANCZOS_3) {
            if (!ensure_image_2d(vk, &vk->img_prev_lanczos_h, prev_width, oh, VK_FORMAT_R8G8B8A8_UNORM,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, vk->rp_rgba)) {
                return false;
            }
        }
    }

    if (out_nv12 != NULL) {
        if (!ensure_image_2d(vk, &vk->img_nv12_y, out_width, out_height, VK_FORMAT_R8_UNORM,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_r8)
            || !ensure_image_2d(vk, &vk->img_nv12_uv, out_width / 2u, out_height / 2u, VK_FORMAT_R8G8_UNORM,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, vk->rp_rg8)) {
            return false;
        }
    }

    VkDeviceSize down_needed = (out_bgra != NULL ? bgra_bytes : 0u)
                             + (out_nv12 != NULL ? nv12_total : 0u)
                             + (do_prev ? prev_bytes : 0u);
    if (down_needed == 0u) {
        return true;
    }
    if (!ensure_staging_buf(vk, &vk->staging_up, min_src, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false)
        || !ensure_staging_buf(vk, &vk->staging_down, down_needed, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) {
        return false;
    }

    /* Copy source planes into upload staging buffer. */
    memcpy(vk->staging_up.mapped, src->data, min_src);

    /* Update descriptor sets for this submission (single GPU owner, fence-synchronized). */
    update_desc_3tex(vk->device, vk->ds_color,
                     vk->samp_nearest, vk->img_y.view,
                     vk->samp_nearest, vk->img_u.view,
                     vk->samp_nearest, is_nv12 ? vk->img_u.view : vk->img_v.view);
    update_desc_3tex(vk->device, vk->ds_scale_a,
                     vk->samp_nearest, vk->img_oriented.view,
                     vk->samp_linear,  vk->img_oriented.view,
                     vk->samp_linear,  vk->lut_img.view);
    if (ssel.effective == TDC_SCALER_LANCZOS_3) {
        update_desc_3tex(vk->device, vk->ds_scale_b,
                         vk->samp_nearest, vk->img_lanczos_h.view,
                         vk->samp_linear,  vk->img_lanczos_h.view,
                         vk->samp_linear,  vk->lut_img.view);
    }
    if (do_prev && prev_ssel.effective == TDC_SCALER_LANCZOS_3) {
        update_desc_3tex(vk->device, vk->ds_prev_scale_b,
                         vk->samp_nearest, vk->img_prev_lanczos_h.view,
                         vk->samp_linear,  vk->img_prev_lanczos_h.view,
                         vk->samp_linear,  vk->lut_img.view);
    }
    if (out_nv12 != NULL) {
        update_desc_1tex(vk->device, vk->ds_nv12, vk->samp_nearest, vk->img_bgra_out.view);
    }

    vkResetFences(vk->device, 1u, &vk->fence);
    vkResetCommandBuffer(vk->cmd_buf, 0);

    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(vk->cmd_buf, &bi) != VK_SUCCESS) {
        return false;
    }

    /* Upload Y, U(or UV), and V(if I420). */
    cmd_barrier_image(vk->cmd_buf, vk->img_y.image,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    cmd_barrier_image(vk->cmd_buf, vk->img_u.image,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    if (!is_nv12) {
        cmd_barrier_image(vk->cmd_buf, vk->img_v.image,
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
    vkCmdCopyBufferToImage(vk->cmd_buf, vk->staging_up.buffer, vk->img_y.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &cpy);

    cpy.bufferOffset = y_bytes;
    cpy.imageExtent = (VkExtent3D){ cw, ch, 1u };
    vkCmdCopyBufferToImage(vk->cmd_buf, vk->staging_up.buffer, vk->img_u.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &cpy);

    if (!is_nv12) {
        cpy.bufferOffset = y_bytes + (size_t)cw * (size_t)ch;
        cpy.imageExtent = (VkExtent3D){ cw, ch, 1u };
        vkCmdCopyBufferToImage(vk->cmd_buf, vk->staging_up.buffer, vk->img_v.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &cpy);
    }

    cmd_barrier_image(vk->cmd_buf, vk->img_y.image,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    cmd_barrier_image(vk->cmd_buf, vk->img_u.image,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    if (!is_nv12) {
        cmd_barrier_image(vk->cmd_buf, vk->img_v.image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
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
    vkCmdBeginRenderPass(vk->cmd_buf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp = { 0.0f, 0.0f, (float)ow, (float)oh, 0.0f, 1.0f };
    VkRect2D sc = { {0, 0}, {ow, oh} };
    vkCmdSetViewport(vk->cmd_buf, 0u, 1u, &vp);
    vkCmdSetScissor(vk->cmd_buf, 0u, 1u, &sc);
    vkCmdBindPipeline(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_color);
    vkCmdBindDescriptorSets(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            vk->pl_3tex, 0u, 1u, &vk->ds_color, 0u, NULL);
    vkCmdPushConstants(vk->cmd_buf, vk->pl_3tex,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0u, sizeof(pc_color), &pc_color);
    vkCmdDraw(vk->cmd_buf, 4u, 1u, 0u, 0u);
    vkCmdEndRenderPass(vk->cmd_buf);

    /* PASS 2a: Output scale -> img_bgra_out */
    record_scale_pass(vk, &rects, ssel.effective, sx, sy, ow, oh,
                      out_width, out_height,
                      &vk->img_lanczos_h, &vk->img_bgra_out, vk->ds_scale_b);

    /* PASS 2b (optional): Preview scale -> dedicated img_prev_bgra (same submission!) */
    if (do_prev) {
        record_scale_pass(vk, &prev_rects, prev_ssel.effective, psx, psy, ow, oh,
                          prev_width, prev_height,
                          &vk->img_prev_lanczos_h, &vk->img_prev_bgra, vk->ds_prev_scale_b);
    }

    /* PASS 3 (optional): nv12_pack.frag.spv -> GPU BT.709 NV12 Y & UV planes */
    if (out_nv12 != NULL) {
        TdcVkPushConstants pc_y = { .axis = {0.0f, 0.0f, 0.0f, 0.0f}, .region = {0.0f, 0.0f, 1.0f, 1.0f} };
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_r8;
        rpbi.framebuffer = vk->img_nv12_y.fb;
        rpbi.renderArea.extent = (VkExtent2D){ out_width, out_height };
        vkCmdBeginRenderPass(vk->cmd_buf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport y_vp = { 0.0f, 0.0f, (float)out_width, (float)out_height, 0.0f, 1.0f };
        VkRect2D y_sc = { {0, 0}, {out_width, out_height} };
        vkCmdSetViewport(vk->cmd_buf, 0u, 1u, &y_vp);
        vkCmdSetScissor(vk->cmd_buf, 0u, 1u, &y_sc);
        vkCmdBindPipeline(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_nv12_y);
        vkCmdBindDescriptorSets(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_1tex, 0u, 1u, &vk->ds_nv12, 0u, NULL);
        vkCmdPushConstants(vk->cmd_buf, vk->pl_1tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_y), &pc_y);
        vkCmdDraw(vk->cmd_buf, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(vk->cmd_buf);

        TdcVkPushConstants pc_uv = { .axis = {1.0f, 0.0f, 0.0f, 0.0f}, .region = {0.0f, 0.0f, 1.0f, 1.0f} };
        uint32_t uvw = out_width / 2u;
        uint32_t uvh = out_height / 2u;
        memset(&rpbi, 0, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = vk->rp_rg8;
        rpbi.framebuffer = vk->img_nv12_uv.fb;
        rpbi.renderArea.extent = (VkExtent2D){ uvw, uvh };
        vkCmdBeginRenderPass(vk->cmd_buf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport uv_vp = { 0.0f, 0.0f, (float)uvw, (float)uvh, 0.0f, 1.0f };
        VkRect2D uv_sc = { {0, 0}, {uvw, uvh} };
        vkCmdSetViewport(vk->cmd_buf, 0u, 1u, &uv_vp);
        vkCmdSetScissor(vk->cmd_buf, 0u, 1u, &uv_sc);
        vkCmdBindPipeline(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipe_nv12_uv);
        vkCmdBindDescriptorSets(vk->cmd_buf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                vk->pl_1tex, 0u, 1u, &vk->ds_nv12, 0u, NULL);
        vkCmdPushConstants(vk->cmd_buf, vk->pl_1tex,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(pc_uv), &pc_uv);
        vkCmdDraw(vk->cmd_buf, 4u, 1u, 0u, 0u);
        vkCmdEndRenderPass(vk->cmd_buf);
    }

    /* Readback copies into persistent cached host-visible staging_down buffer. */
    VkDeviceSize down_off = 0u;
    VkDeviceSize bgra_off = 0u;
    VkDeviceSize prev_off = 0u;
    VkDeviceSize nv12_off = 0u;

    if (out_bgra != NULL) {
        cmd_barrier_image(vk->cmd_buf, vk->img_bgra_out.image,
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
        rcpy.imageExtent = (VkExtent3D){ out_width, out_height, 1u };
        vkCmdCopyImageToBuffer(vk->cmd_buf, vk->img_bgra_out.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);
        down_off += bgra_bytes;
    }

    if (do_prev) {
        cmd_barrier_image(vk->cmd_buf, vk->img_prev_bgra.image,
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
        rcpy.imageExtent = (VkExtent3D){ prev_width, prev_height, 1u };
        vkCmdCopyImageToBuffer(vk->cmd_buf, vk->img_prev_bgra.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);
        down_off += prev_bytes;
    }

    if (out_nv12 != NULL) {
        nv12_off = down_off;
        VkBufferImageCopy rcpy;
        memset(&rcpy, 0, sizeof(rcpy));
        rcpy.bufferOffset = nv12_off;
        rcpy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rcpy.imageSubresource.layerCount = 1u;
        rcpy.imageExtent = (VkExtent3D){ out_width, out_height, 1u };
        vkCmdCopyImageToBuffer(vk->cmd_buf, vk->img_nv12_y.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);

        rcpy.bufferOffset = nv12_off + nv12_y_bytes;
        rcpy.imageExtent = (VkExtent3D){ out_width / 2u, out_height / 2u, 1u };
        vkCmdCopyImageToBuffer(vk->cmd_buf, vk->img_nv12_uv.image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               vk->staging_down.buffer, 1u, &rcpy);
    }

    if (vkEndCommandBuffer(vk->cmd_buf) != VK_SUCCESS) {
        return false;
    }

    VkSubmitInfo si;
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &vk->cmd_buf;
    if (vkQueueSubmit(vk->gfx_queue, 1u, &si, vk->fence) != VK_SUCCESS) {
        return false;
    }
    if (vkWaitForFences(vk->device, 1u, &vk->fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        return false;
    }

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
    if (out_bgra != NULL) {
        memcpy(out_bgra, mapped + bgra_off, bgra_bytes);
    }
    if (do_prev) {
        memcpy(prev_bgra, mapped + prev_off, prev_bytes);
    }
    if (out_nv12 != NULL) {
        memcpy(out_nv12, mapped + nv12_off, nv12_total);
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
    return compose_internal(vk, src, comp, target,
                            out_width, out_height,
                            out_bgra, out_bgra_cap,
                            out_nv12, out_nv12_cap,
                            0u, 0u, NULL, 0u);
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
    return compose_internal(vk, src, comp, TDC_COMPOSITION_OUTPUT,
                            out_width, out_height,
                            out_bgra, out_bgra_cap,
                            out_nv12, out_nv12_cap,
                            prev_width, prev_height,
                            prev_bgra, prev_bgra_cap);
}

void tdc_vk_renderer_destroy(TdcVkRenderer *vk)
{
    if (vk == NULL) {
        return;
    }
    if (vk->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(vk->device);

        destroy_buf_res(vk->device, &vk->staging_up);
        destroy_buf_res(vk->device, &vk->staging_down);
        destroy_image_res(vk->device, &vk->lut_img);
        destroy_image_res(vk->device, &vk->img_y);
        destroy_image_res(vk->device, &vk->img_u);
        destroy_image_res(vk->device, &vk->img_v);
        destroy_image_res(vk->device, &vk->img_oriented);
        destroy_image_res(vk->device, &vk->img_lanczos_h);
        destroy_image_res(vk->device, &vk->img_bgra_out);
        destroy_image_res(vk->device, &vk->img_prev_lanczos_h);
        destroy_image_res(vk->device, &vk->img_prev_bgra);
        destroy_image_res(vk->device, &vk->img_nv12_y);
        destroy_image_res(vk->device, &vk->img_nv12_uv);

        if (vk->desc_pool != VK_NULL_HANDLE)       vkDestroyDescriptorPool(vk->device, vk->desc_pool, NULL);
        if (vk->pipe_color != VK_NULL_HANDLE)      vkDestroyPipeline(vk->device, vk->pipe_color, NULL);
        if (vk->pipe_scale_rgba != VK_NULL_HANDLE) vkDestroyPipeline(vk->device, vk->pipe_scale_rgba, NULL);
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

        if (vk->vert_quad != VK_NULL_HANDLE)  vkDestroyShaderModule(vk->device, vk->vert_quad, NULL);
        if (vk->frag_color != VK_NULL_HANDLE) vkDestroyShaderModule(vk->device, vk->frag_color, NULL);
        if (vk->frag_scale != VK_NULL_HANDLE) vkDestroyShaderModule(vk->device, vk->frag_scale, NULL);
        if (vk->frag_nv12 != VK_NULL_HANDLE)  vkDestroyShaderModule(vk->device, vk->frag_nv12, NULL);
        if (vk->fence != VK_NULL_HANDLE)      vkDestroyFence(vk->device, vk->fence, NULL);
        if (vk->cmd_pool != VK_NULL_HANDLE)   vkDestroyCommandPool(vk->device, vk->cmd_pool, NULL);
        vkDestroyDevice(vk->device, NULL);
    }
    if (vk->instance != VK_NULL_HANDLE) {
        vkDestroyInstance(vk->instance, NULL);
    }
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
