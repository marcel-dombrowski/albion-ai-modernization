#include "vk_renderer.h"
#include "spv_shaders.h"
#include <SDL2/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAMES_IN_FLIGHT 2
#define MAX_3D_VERTS         262144u

typedef struct {
    float rect[4];
    float params0[4];
    float params1[4];
    float params2[4];
} Push2D;

typedef struct {
    float v[5][4];
} Push3D;

/* Memory one 3D frame is handed over in: vertices, palette, changed atlas rows */
typedef struct {
    VkBuffer       buf;
    VkDeviceMemory mem;
    uint8_t       *map;
} Frame3D;

#define FRAME3D_PALETTE_OFF ((VkDeviceSize)MAX_3D_VERTS * sizeof(VkVert3D))
#define FRAME3D_ATLAS_OFF   (FRAME3D_PALETTE_OFF + VK3D_PALETTE_W * VK3D_PALETTE_H * 4u)
#define FRAME3D_SIZE        (FRAME3D_ATLAS_OFF + VK3D_ATLAS_W * VK3D_ATLAS_H)

typedef struct {
    VkImage        img;
    VkDeviceMemory mem;
    VkImageView    view;
    VkBuffer       staging;
    VkDeviceMemory staging_mem;
    void          *staging_map;
    size_t         staging_size;
    int            w, h;
    bool           valid;
} VkDynTex;

static SDL_Window      *g_win = NULL;
static VkInstance       g_inst = VK_NULL_HANDLE;
static VkSurfaceKHR     g_surf = VK_NULL_HANDLE;
static VkPhysicalDevice g_phys = VK_NULL_HANDLE;
static VkDevice         g_dev = VK_NULL_HANDLE;
static uint32_t         g_qfam = 0;
static VkQueue          g_queue = VK_NULL_HANDLE;

static VkSwapchainKHR   g_swap = VK_NULL_HANDLE;
static VkFormat         g_swap_fmt = VK_FORMAT_B8G8R8A8_UNORM;
static VkExtent2D       g_extent = {0, 0};
static uint32_t         g_swap_count = 0;
static VkImage          g_swap_imgs[8];
static VkImageView      g_swap_views[8];
static VkFramebuffer    g_fbs[8];

static VkRenderPass     g_rp = VK_NULL_HANDLE;
static VkRenderPass     g_rp_offscreen = VK_NULL_HANDLE;
static VkCommandPool    g_cpool = VK_NULL_HANDLE;
static VkCommandBuffer  g_cmds[MAX_FRAMES_IN_FLIGHT];
static VkSemaphore      g_sem_avail[MAX_FRAMES_IN_FLIGHT];
static VkSemaphore      g_sem_done[MAX_FRAMES_IN_FLIGHT];
static VkFence          g_fences[MAX_FRAMES_IN_FLIGHT];
static uint32_t         g_frame = 0;

static VkDescriptorSetLayout g_dsl = VK_NULL_HANDLE;
static VkDescriptorPool      g_dpool = VK_NULL_HANDLE;
static VkDescriptorSet       g_ds_2d = VK_NULL_HANDLE;
static VkDescriptorSet       g_ds_windows = VK_NULL_HANDLE;
static VkDescriptorSet       g_ds_3d = VK_NULL_HANDLE;
static VkDescriptorSetLayout g_dsl_3d = VK_NULL_HANDLE;
static VkSampler             g_samp_linear = VK_NULL_HANDLE;
static VkSampler             g_samp_nearest = VK_NULL_HANDLE;

static VkPipelineLayout g_pl_2d = VK_NULL_HANDLE;
static VkPipelineLayout g_pl_3d = VK_NULL_HANDLE;
static VkPipeline       g_pipe_2d = VK_NULL_HANDLE;
static VkPipeline       g_pipe_overlay = VK_NULL_HANDLE;
static VkPipeline       g_pipe_3d = VK_NULL_HANDLE;

static VkDynTex         g_tex_2d;
static VkDynTex         g_tex_windows; /* the game's windows over the 3D view */
static VkImage          g_atlas_img, g_palette_img;
static VkDeviceMemory   g_atlas_mem, g_palette_mem;
static VkImageView      g_atlas_view, g_palette_view;
static Frame3D          g_frame3d[MAX_FRAMES_IN_FLIGHT + 1]; /* The last one is for offscreen pictures */
static int              g_atlas_y0 = VK3D_ATLAS_H, g_atlas_y1 = 0; /* Rows not yet handed to the GPU */

static bool             g_ready = false;

static uint32_t find_mem_type(uint32_t type_bits, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    return 0;
}

static VkShaderModule create_shader(const uint32_t *code, size_t size) {
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = size;
    ci.pCode = code;
    VkShaderModule mod = VK_NULL_HANDLE;
    vkCreateShaderModule(g_dev, &ci, NULL, &mod);
    return mod;
}

static VkCommandBuffer begin_oneshot(void) {
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = g_cpool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(g_dev, &ai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}

static void end_oneshot(VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(g_queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(g_queue);
    vkFreeCommandBuffers(g_dev, g_cpool, 1, &cb);
}

static void cmd_img_barrier(VkCommandBuffer cb, VkImage img,
                            VkImageLayout old_l, VkImageLayout new_l,
                            VkAccessFlags src_a, VkAccessFlags dst_a,
                            VkPipelineStageFlags src_s, VkPipelineStageFlags dst_s) {
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.oldLayout = old_l;
    b.newLayout = new_l;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    b.srcAccessMask = src_a;
    b.dstAccessMask = dst_a;
    vkCmdPipelineBarrier(cb, src_s, dst_s, 0, 0, NULL, 0, NULL, 1, &b);
}

static void destroy_dyntex(VkDynTex *t) {
    if (!t->valid) return;
    vkDeviceWaitIdle(g_dev);
    if (t->staging_map) vkUnmapMemory(g_dev, t->staging_mem);
    if (t->staging) vkDestroyBuffer(g_dev, t->staging, NULL);
    if (t->staging_mem) vkFreeMemory(g_dev, t->staging_mem, NULL);
    if (t->view) vkDestroyImageView(g_dev, t->view, NULL);
    if (t->img) vkDestroyImage(g_dev, t->img, NULL);
    if (t->mem) vkFreeMemory(g_dev, t->mem, NULL);
    memset(t, 0, sizeof(*t));
}

static void update_descriptor(VkDescriptorSet ds, uint32_t binding, VkImageView view, VkSampler samp) {
    VkDescriptorImageInfo ii = {0};
    ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    ii.imageView = view;
    ii.sampler = samp;
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstSet = ds;
    w.dstBinding = binding;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.descriptorCount = 1;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(g_dev, 1, &w, 0, NULL);
}

/* A sampled picture in GPU memory, ready for the fragment shader */
static bool create_texture(VkFormat fmt, int w, int h, VkImage *img, VkDeviceMemory *mem, VkImageView *view) {
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent.width = (uint32_t)w;
    ici.extent.height = (uint32_t)h;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g_dev, &ici, NULL, img) != VK_SUCCESS) return false;

    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g_dev, *img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(g_dev, &mai, NULL, mem) != VK_SUCCESS) return false;
    vkBindImageMemory(g_dev, *img, *mem, 0);

    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = *img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = fmt;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g_dev, &vci, NULL, view) != VK_SUCCESS) return false;

    VkCommandBuffer cb = begin_oneshot();
    cmd_img_barrier(cb, *img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    0, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    end_oneshot(cb);
    return true;
}

/* A buffer the CPU writes (or reads) directly */
static bool create_host_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                               VkBuffer *buf, VkDeviceMemory *mem, void **map) {
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = size;
    bci.usage = usage;
    if (vkCreateBuffer(g_dev, &bci, NULL, buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_dev, *buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(g_dev, &mai, NULL, mem) != VK_SUCCESS) return false;
    vkBindBufferMemory(g_dev, *buf, *mem, 0);
    return vkMapMemory(g_dev, *mem, 0, size, 0, map) == VK_SUCCESS;
}

static bool ensure_dyntex(VkDynTex *t, int w, int h, VkDescriptorSet ds, VkSampler samp) {
    if (t->valid && t->w == w && t->h == h) return true;
    destroy_dyntex(t);

    if (!create_texture(VK_FORMAT_B8G8R8A8_UNORM, w, h, &t->img, &t->mem, &t->view)) return false;
    size_t sz = (size_t)w * (size_t)h * 4u;
    if (!create_host_buffer(sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &t->staging, &t->staging_mem, &t->staging_map)) return false;
    memset(t->staging_map, 0, sz);

    t->staging_size = sz;
    t->w = w; t->h = h; t->valid = true;
    update_descriptor(ds, 0, t->view, samp);
    return true;
}

static void cmd_upload_dyntex(VkCommandBuffer cb, VkDynTex *t, const uint32_t *pixels) {
    memcpy(t->staging_map, pixels, t->staging_size);
    cmd_img_barrier(cb, t->img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy reg = {0};
    reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    reg.imageSubresource.layerCount = 1;
    reg.imageExtent.width = (uint32_t)t->w;
    reg.imageExtent.height = (uint32_t)t->h;
    reg.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(cb, t->staging, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
    cmd_img_barrier(cb, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

static void destroy_swapchain(void) {
    for (uint32_t i = 0; i < g_swap_count; i++) {
        if (g_fbs[i]) vkDestroyFramebuffer(g_dev, g_fbs[i], NULL);
        if (g_swap_views[i]) vkDestroyImageView(g_dev, g_swap_views[i], NULL);
        g_fbs[i] = VK_NULL_HANDLE;
        g_swap_views[i] = VK_NULL_HANDLE;
    }
    g_swap_count = 0;
    if (g_swap)       { vkDestroySwapchainKHR(g_dev, g_swap, NULL);    g_swap       = VK_NULL_HANDLE; }
}

static bool create_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys, g_surf, &caps);

    int dw = 0, dh = 0;
    SDL_Vulkan_GetDrawableSize(g_win, &dw, &dh);
    if (dw <= 0 || dh <= 0) { dw = 1280; dh = 720; }
    if (caps.currentExtent.width != 0xFFFFFFFFu && caps.currentExtent.width > 0) {
        g_extent = caps.currentExtent;
    } else {
        g_extent.width = (uint32_t)dw;
        g_extent.height = (uint32_t)dh;
    }

    uint32_t fmts_n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surf, &fmts_n, NULL);
    VkSurfaceFormatKHR fmts[32];
    if (fmts_n > 32) fmts_n = 32;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surf, &fmts_n, fmts);
    VkSurfaceFormatKHR chosen = fmts[0];
    for (uint32_t i = 0; i < fmts_n; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM &&
            fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = fmts[i];
            break;
        }
    }
    g_swap_fmt = chosen.format;

    uint32_t img_cnt = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_cnt > caps.maxImageCount) img_cnt = caps.maxImageCount;
    if (img_cnt > 8) img_cnt = 8;

    VkSwapchainCreateInfoKHR sci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    sci.surface = g_surf;
    sci.minImageCount = img_cnt;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = g_extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(g_dev, &sci, NULL, &g_swap) != VK_SUCCESS) return false;

    vkGetSwapchainImagesKHR(g_dev, g_swap, &g_swap_count, NULL);
    if (g_swap_count > 8) g_swap_count = 8;
    vkGetSwapchainImagesKHR(g_dev, g_swap, &g_swap_count, g_swap_imgs);

    for (uint32_t i = 0; i < g_swap_count; i++) {
        VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vci.image = g_swap_imgs[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = g_swap_fmt;
        vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vci.subresourceRange.levelCount = 1;
        vci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(g_dev, &vci, NULL, &g_swap_views[i]) != VK_SUCCESS) return false;

        VkFramebufferCreateInfo fci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fci.renderPass = g_rp;
        fci.attachmentCount = 1;
        fci.pAttachments = &g_swap_views[i];
        fci.width = g_extent.width;
        fci.height = g_extent.height;
        fci.layers = 1;
        if (vkCreateFramebuffer(g_dev, &fci, NULL, &g_fbs[i]) != VK_SUCCESS) return false;
    }
    return true;
}

static bool recreate_swapchain(void) {
    vkDeviceWaitIdle(g_dev);
    destroy_swapchain();
    return create_swapchain();
}

static bool create_pipelines(void) {
    VkShaderModule m_q2v = create_shader(spv_quad2d_vert, spv_quad2d_vert_size);
    VkShaderModule m_q2f = create_shader(spv_quad2d_frag, spv_quad2d_frag_size);
    VkShaderModule m_ovf = create_shader(spv_overlay_frag, spv_overlay_frag_size);
    VkShaderModule m_3dv = create_shader(spv_world3d_vert, spv_world3d_vert_size);
    VkShaderModule m_3df = create_shader(spv_world3d_frag, spv_world3d_frag_size);

    /* Pipeline layouts */
    VkPushConstantRange pcr2 = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push2D) };
    VkPipelineLayoutCreateInfo plci2 = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci2.setLayoutCount = 1; plci2.pSetLayouts = &g_dsl;
    plci2.pushConstantRangeCount = 1; plci2.pPushConstantRanges = &pcr2;
    vkCreatePipelineLayout(g_dev, &plci2, NULL, &g_pl_2d);

    VkPushConstantRange pcr3 = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push3D) };
    VkPipelineLayoutCreateInfo plci3 = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci3.setLayoutCount = 1; plci3.pSetLayouts = &g_dsl_3d;
    plci3.pushConstantRangeCount = 1; plci3.pPushConstantRanges = &pcr3;
    vkCreatePipelineLayout(g_dev, &plci3, NULL, &g_pl_3d);

    VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dyn.dynamicStateCount = 2; dyn.pDynamicStates = dyn_states;

    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rast = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rast.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    /* 1. 2D Opaque Pipeline */
    {
        VkPipelineShaderStageCreateInfo st[2] = {
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,   m_q2v, "main", NULL },
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, m_q2f, "main", NULL },
        };
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        VkPipelineColorBlendAttachmentState cba = {0};
        cba.colorWriteMask = 0xFu;
        VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        cb.attachmentCount = 1; cb.pAttachments = &cba;

        VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        pci.stageCount = 2; pci.pStages = st;
        pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp; pci.pRasterizationState = &rast;
        pci.pMultisampleState = &ms; pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb; pci.pDynamicState = &dyn;
        pci.layout = g_pl_2d; pci.renderPass = g_rp;
        vkCreateGraphicsPipelines(g_dev, VK_NULL_HANDLE, 1, &pci, NULL, &g_pipe_2d);

        /* 2. Overlay Alpha-Blended Pipeline */
        st[1].module = m_ovf;
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        vkCreateGraphicsPipelines(g_dev, VK_NULL_HANDLE, 1, &pci, NULL, &g_pipe_overlay);
    }

    /* 3. 3D World Pipeline */
    {
        VkPipelineShaderStageCreateInfo st[2] = {
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,   m_3dv, "main", NULL },
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, m_3df, "main", NULL },
        };
        VkVertexInputBindingDescription bind = { 0, sizeof(VkVert3D), VK_VERTEX_INPUT_RATE_VERTEX };
        VkVertexInputAttributeDescription attrs[4] = {
            { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(VkVert3D, x) },
            { 1, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(VkVert3D, u) },
            { 2, 0, VK_FORMAT_R16G16B16A16_UINT,   offsetof(VkVert3D, rect) },
            { 3, 0, VK_FORMAT_R32_UINT,            offsetof(VkVert3D, flags) },
        };
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &bind;
        vi.vertexAttributeDescriptionCount = 4; vi.pVertexAttributeDescriptions = attrs;

        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };

        /* Painted far to near like the original; colours are premultiplied by their alpha */
        VkPipelineColorBlendAttachmentState cba = {0};
        cba.colorWriteMask = 0xFu;
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        cb.attachmentCount = 1; cb.pAttachments = &cba;

        VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        pci.stageCount = 2; pci.pStages = st;
        pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp; pci.pRasterizationState = &rast;
        pci.pMultisampleState = &ms; pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb; pci.pDynamicState = &dyn;
        pci.layout = g_pl_3d; pci.renderPass = g_rp;
        vkCreateGraphicsPipelines(g_dev, VK_NULL_HANDLE, 1, &pci, NULL, &g_pipe_3d);
    }

    vkDestroyShaderModule(g_dev, m_q2v, NULL);
    vkDestroyShaderModule(g_dev, m_q2f, NULL);
    vkDestroyShaderModule(g_dev, m_ovf, NULL);
    vkDestroyShaderModule(g_dev, m_3dv, NULL);
    vkDestroyShaderModule(g_dev, m_3df, NULL);
    return (g_pipe_2d != VK_NULL_HANDLE && g_pipe_overlay != VK_NULL_HANDLE && g_pipe_3d != VK_NULL_HANDLE);
}

bool vk_renderer_init(SDL_Window *win) {
    g_win = win;
    unsigned int ext_cnt = 0;
    if (!SDL_Vulkan_GetInstanceExtensions(win, &ext_cnt, NULL)) {
        fprintf(stderr, "[VK] SDL_Vulkan_GetInstanceExtensions failed: %s\n", SDL_GetError());
        return false;
    }
    const char **exts = (const char **)calloc(ext_cnt, sizeof(char *));
    SDL_Vulkan_GetInstanceExtensions(win, &ext_cnt, exts);

    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    ai.pApplicationName = "Albion Linux";
    ai.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &ai;
    ici.enabledExtensionCount = ext_cnt;
    ici.ppEnabledExtensionNames = exts;
    VkResult r = vkCreateInstance(&ici, NULL, &g_inst);
    free(exts);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[VK] vkCreateInstance failed (%d)\n", r);
        return false;
    }

    if (!SDL_Vulkan_CreateSurface(win, g_inst, &g_surf)) {
        fprintf(stderr, "[VK] SDL_Vulkan_CreateSurface failed: %s\n", SDL_GetError());
        return false;
    }

    uint32_t dev_n = 0;
    vkEnumeratePhysicalDevices(g_inst, &dev_n, NULL);
    if (dev_n == 0) { fprintf(stderr, "[VK] No Vulkan GPUs found\n"); return false; }
    VkPhysicalDevice devs[16];
    if (dev_n > 16) dev_n = 16;
    vkEnumeratePhysicalDevices(g_inst, &dev_n, devs);

    g_phys = devs[0];
    for (uint32_t i = 0; i < dev_n; i++) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devs[i], &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            g_phys = devs[i];
            break;
        }
    }
    VkPhysicalDeviceProperties pprops;
    vkGetPhysicalDeviceProperties(g_phys, &pprops);
    fprintf(stderr, "[VK] Using GPU: %s\n", pprops.deviceName);

    uint32_t qf_n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &qf_n, NULL);
    VkQueueFamilyProperties qfs[32];
    if (qf_n > 32) qf_n = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &qf_n, qfs);
    g_qfam = 0;
    for (uint32_t i = 0; i < qf_n; i++) {
        VkBool32 pres = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_phys, i, g_surf, &pres);
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && pres) {
            g_qfam = i;
            break;
        }
    }

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = g_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qprio;

    const char *dev_exts[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = dev_exts;
    if (vkCreateDevice(g_phys, &dci, NULL, &g_dev) != VK_SUCCESS) {
        fprintf(stderr, "[VK] vkCreateDevice failed\n");
        return false;
    }
    vkGetDeviceQueue(g_dev, g_qfam, 0, &g_queue);

    /* Pick surface format first so render pass matches */
    uint32_t fmts_n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surf, &fmts_n, NULL);
    VkSurfaceFormatKHR fmts[32];
    if (fmts_n > 32) fmts_n = 32;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surf, &fmts_n, fmts);
    g_swap_fmt = fmts[0].format;
    for (uint32_t i = 0; i < fmts_n; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) { g_swap_fmt = fmts[i].format; break; }
    }

    /* Render pass, and the same one for pictures that are read back instead of shown */
    VkAttachmentDescription att = {0};
    att.format = g_swap_fmt;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = {0};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1; sp.pColorAttachments = &cref;

    VkSubpassDependency dep = {0};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rpci.attachmentCount = 1; rpci.pAttachments = &att;
    rpci.subpassCount = 1; rpci.pSubpasses = &sp;
    rpci.dependencyCount = 1; rpci.pDependencies = &dep;
    if (vkCreateRenderPass(g_dev, &rpci, NULL, &g_rp) != VK_SUCCESS) return false;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    if (vkCreateRenderPass(g_dev, &rpci, NULL, &g_rp_offscreen) != VK_SUCCESS) return false;

    /* Command pool & sync objects */
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpci.queueFamilyIndex = g_qfam;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(g_dev, &cpci, NULL, &g_cpool);

    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = g_cpool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = MAX_FRAMES_IN_FLIGHT;
    vkAllocateCommandBuffers(g_dev, &cbai, g_cmds);

    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        vkCreateSemaphore(g_dev, &sci, NULL, &g_sem_avail[i]);
        vkCreateSemaphore(g_dev, &sci, NULL, &g_sem_done[i]);
        vkCreateFence(g_dev, &fci, NULL, &g_fences[i]);
    }

    /* Descriptors & samplers */
    VkDescriptorSetLayoutBinding dslb[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dslci.pBindings = dslb;
    dslci.bindingCount = 1;
    vkCreateDescriptorSetLayout(g_dev, &dslci, NULL, &g_dsl);
    dslci.bindingCount = 2;
    vkCreateDescriptorSetLayout(g_dev, &dslci, NULL, &g_dsl_3d);

    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dpci.maxSets = 3; dpci.poolSizeCount = 1; dpci.pPoolSizes = &dps;
    vkCreateDescriptorPool(g_dev, &dpci, NULL, &g_dpool);

    VkDescriptorSetLayout dsls[3] = { g_dsl, g_dsl_3d, g_dsl };
    VkDescriptorSet dsets[3];
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    dsai.descriptorPool = g_dpool; dsai.descriptorSetCount = 3; dsai.pSetLayouts = dsls;
    vkAllocateDescriptorSets(g_dev, &dsai, dsets);
    g_ds_2d = dsets[0];
    g_ds_3d = dsets[1];
    g_ds_windows = dsets[2];

    VkSamplerCreateInfo spci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    spci.magFilter = VK_FILTER_LINEAR; spci.minFilter = VK_FILTER_LINEAR;
    spci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    spci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(g_dev, &spci, NULL, &g_samp_linear);

    spci.magFilter = VK_FILTER_NEAREST; spci.minFilter = VK_FILTER_NEAREST;
    vkCreateSampler(g_dev, &spci, NULL, &g_samp_nearest);

    /* 3D view: pictures as palette indices, colours per brightness, memory for each frame */
    if (!create_texture(VK_FORMAT_R8_UNORM, VK3D_ATLAS_W, VK3D_ATLAS_H, &g_atlas_img, &g_atlas_mem, &g_atlas_view)) return false;
    if (!create_texture(VK_FORMAT_B8G8R8A8_UNORM, VK3D_PALETTE_W, VK3D_PALETTE_H, &g_palette_img, &g_palette_mem, &g_palette_view)) return false;
    update_descriptor(g_ds_3d, 0, g_atlas_view, g_samp_nearest);
    update_descriptor(g_ds_3d, 1, g_palette_view, g_samp_nearest);
    for (int i = 0; i <= MAX_FRAMES_IN_FLIGHT; i++) {
        if (!create_host_buffer(FRAME3D_SIZE, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                &g_frame3d[i].buf, &g_frame3d[i].mem, (void **)&g_frame3d[i].map)) return false;
    }

    if (!create_swapchain()) return false;
    if (!create_pipelines()) return false;

    g_ready = true;
    fprintf(stderr, "[VK] Vulkan renderer ready (%ux%u)\n", g_extent.width, g_extent.height);
    return true;
}

void vk_renderer_shutdown(void) {
    if (!g_ready) return;
    g_ready = false;
    vkDeviceWaitIdle(g_dev);
    destroy_dyntex(&g_tex_2d);
    destroy_dyntex(&g_tex_windows);
    for (int i = 0; i <= MAX_FRAMES_IN_FLIGHT; i++) {
        vkDestroyBuffer(g_dev, g_frame3d[i].buf, NULL);
        vkFreeMemory(g_dev, g_frame3d[i].mem, NULL);
    }
    vkDestroyImageView(g_dev, g_atlas_view, NULL);
    vkDestroyImage(g_dev, g_atlas_img, NULL);
    vkFreeMemory(g_dev, g_atlas_mem, NULL);
    vkDestroyImageView(g_dev, g_palette_view, NULL);
    vkDestroyImage(g_dev, g_palette_img, NULL);
    vkFreeMemory(g_dev, g_palette_mem, NULL);
    destroy_swapchain();
    vkDestroyPipeline(g_dev, g_pipe_2d, NULL);
    vkDestroyPipeline(g_dev, g_pipe_overlay, NULL);
    vkDestroyPipeline(g_dev, g_pipe_3d, NULL);
    vkDestroyPipelineLayout(g_dev, g_pl_2d, NULL);
    vkDestroyPipelineLayout(g_dev, g_pl_3d, NULL);
    vkDestroySampler(g_dev, g_samp_linear, NULL);
    vkDestroySampler(g_dev, g_samp_nearest, NULL);
    vkDestroyDescriptorPool(g_dev, g_dpool, NULL);
    vkDestroyDescriptorSetLayout(g_dev, g_dsl, NULL);
    vkDestroyDescriptorSetLayout(g_dev, g_dsl_3d, NULL);
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        vkDestroySemaphore(g_dev, g_sem_avail[i], NULL);
        vkDestroySemaphore(g_dev, g_sem_done[i], NULL);
        vkDestroyFence(g_dev, g_fences[i], NULL);
    }
    vkDestroyCommandPool(g_dev, g_cpool, NULL);
    vkDestroyRenderPass(g_dev, g_rp, NULL);
    vkDestroyRenderPass(g_dev, g_rp_offscreen, NULL);
    vkDestroyDevice(g_dev, NULL);
    vkDestroySurfaceKHR(g_inst, g_surf, NULL);
    vkDestroyInstance(g_inst, NULL);
}

void vk_renderer_get_drawable_size(int *w, int *h) {
    if (g_win) SDL_Vulkan_GetDrawableSize(g_win, w, h);
    else { *w = (int)g_extent.width; *h = (int)g_extent.height; }
}

static bool begin_frame(uint32_t *out_img_idx, VkCommandBuffer *out_cb) {
    int dw = 0, dh = 0;
    SDL_Vulkan_GetDrawableSize(g_win, &dw, &dh);
    if (dw <= 0 || dh <= 0) return false;
    if ((uint32_t)dw != g_extent.width || (uint32_t)dh != g_extent.height) {
        if (!recreate_swapchain()) return false;
    }

    uint32_t fi = g_frame;
    vkWaitForFences(g_dev, 1, &g_fences[fi], VK_TRUE, UINT64_MAX);
    VkResult r = vkAcquireNextImageKHR(g_dev, g_swap, UINT64_MAX, g_sem_avail[fi], VK_NULL_HANDLE, out_img_idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        recreate_swapchain();
        return false;
    }
    vkResetFences(g_dev, 1, &g_fences[fi]);
    VkCommandBuffer cb = g_cmds[fi];
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    vkBeginCommandBuffer(cb, &bi);
    *out_cb = cb;
    return true;
}

static void end_frame(uint32_t img_idx, VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    uint32_t fi = g_frame;
    VkPipelineStageFlags wait_st = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &g_sem_avail[fi];
    si.pWaitDstStageMask = &wait_st;
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &g_sem_done[fi];
    vkQueueSubmit(g_queue, 1, &si, g_fences[fi]);

    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &g_sem_done[fi];
    pi.swapchainCount = 1; pi.pSwapchains = &g_swap;
    pi.pImageIndices = &img_idx;
    VkResult r = vkQueuePresentKHR(g_queue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        recreate_swapchain();
    }
    g_frame = (g_frame + 1) % MAX_FRAMES_IN_FLIGHT;
}

void vk_renderer_present_2d(const uint32_t *argb, int tex_w, int tex_h,
                            int dst_x, int dst_y, int dst_w, int dst_h,
                            int filter_mode, const VkPresentParams *p) {
    if (!g_ready || !argb || tex_w <= 0 || tex_h <= 0) return;
    if (!ensure_dyntex(&g_tex_2d, tex_w, tex_h, g_ds_2d, g_samp_linear)) return;

    uint32_t img_idx = 0;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (!begin_frame(&img_idx, &cb)) return;

    cmd_upload_dyntex(cb, &g_tex_2d, argb);

    VkClearValue clear = {0};
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rpbi.renderPass = g_rp;
    rpbi.framebuffer = g_fbs[img_idx];
    rpbi.renderArea.extent = g_extent;
    rpbi.clearValueCount = 1; rpbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp = { (float)dst_x, (float)dst_y, (float)dst_w, (float)dst_h, 0.0f, 1.0f };
    VkRect2D sc = { { dst_x < 0 ? 0 : dst_x, dst_y < 0 ? 0 : dst_y },
                    { (uint32_t)(dst_w > 0 ? dst_w : 1), (uint32_t)(dst_h > 0 ? dst_h : 1) } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);

    Push2D pc;
    pc.rect[0] = -1.0f; pc.rect[1] = -1.0f; pc.rect[2] = 1.0f; pc.rect[3] = 1.0f;
    pc.params0[0] = (float)tex_w; pc.params0[1] = (float)tex_h;
    pc.params0[2] = (float)dst_w; pc.params0[3] = (float)dst_h;
    pc.params1[0] = (float)filter_mode;
    pc.params1[1] = (p && p->bloom_2d) ? 1.0f : 0.0f;
    pc.params1[2] = (p && p->zoom_2d > 1.0f) ? p->zoom_2d : 1.0f;
    pc.params1[3] = (p && p->in_3d_mode) ? 1.0f : 0.0f;
    pc.params2[0] = p ? p->comfort_vig : 0.0f;
    pc.params2[1] = (p && p->show_fixation_dot) ? 1.0f : 0.0f;
    pc.params2[2] = (p && p->show_compass) ? 1.0f : 0.0f;
    pc.params2[3] = p ? p->yaw_norm : 0.0f;

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe_2d);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pl_2d, 0, 1, &g_ds_2d, 0, NULL);
    vkCmdPushConstants(cb, g_pl_2d, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cb, 4, 1, 0, 0);

    vkCmdEndRenderPass(cb);
    end_frame(img_idx, cb);
}

/* Hand the scene to the GPU: vertices, palette, changed parts of the atlas (outside a render pass) */
static void cmd_upload_3d(VkCommandBuffer cb, Frame3D *f, const VkScene3D *scene) {
    uint32_t n = scene->vert_count < MAX_3D_VERTS ? scene->vert_count : MAX_3D_VERTS;
    memcpy(f->map, scene->verts, n * sizeof(VkVert3D));
    memcpy(f->map + FRAME3D_PALETTE_OFF, scene->palette, VK3D_PALETTE_W * VK3D_PALETTE_H * 4u);

    int y0 = g_atlas_y0, y1 = g_atlas_y1;
    VkImage imgs[2] = { g_palette_img, g_atlas_img };
    for (int i = 0; i < (y0 < y1 ? 2 : 1); i++) {
        cmd_img_barrier(cb, imgs[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy reg = {0};
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.layerCount = 1;
        reg.imageExtent.depth = 1;
        if (i == 0) {
            reg.bufferOffset = FRAME3D_PALETTE_OFF;
            reg.imageExtent.width = VK3D_PALETTE_W;
            reg.imageExtent.height = VK3D_PALETTE_H;
        } else {
            memcpy(f->map + FRAME3D_ATLAS_OFF, scene->atlas + (size_t)y0 * VK3D_ATLAS_W, (size_t)(y1 - y0) * VK3D_ATLAS_W);
            reg.bufferOffset = FRAME3D_ATLAS_OFF;
            reg.imageOffset.y = y0;
            reg.imageExtent.width = VK3D_ATLAS_W;
            reg.imageExtent.height = (uint32_t)(y1 - y0);
        }
        vkCmdCopyBufferToImage(cb, f->buf, imgs[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        cmd_img_barrier(cb, imgs[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }
    g_atlas_y0 = VK3D_ATLAS_H; g_atlas_y1 = 0;
}

/* Remember changed atlas rows until a frame really takes them */
static void note_atlas_changes(const VkScene3D *scene) {
    if (scene->dirty_y0 >= scene->dirty_y1) return;
    if (scene->dirty_y0 < g_atlas_y0) g_atlas_y0 = scene->dirty_y0;
    if (scene->dirty_y1 > g_atlas_y1) g_atlas_y1 = scene->dirty_y1;
}

static void cmd_draw_3d(VkCommandBuffer cb, const Frame3D *f, const VkScene3D *scene, VkExtent2D size) {
    VkViewport vp = { 0.0f, 0.0f, (float)size.width, (float)size.height, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, size };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    VkDeviceSize off = 0;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe_3d);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pl_3d, 0, 1, &g_ds_3d, 0, NULL);
    vkCmdBindVertexBuffers(cb, 0, 1, &f->buf, &off);
    vkCmdPushConstants(cb, g_pl_3d, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push3D), scene->push);
    vkCmdDraw(cb, scene->vert_count < MAX_3D_VERTS ? scene->vert_count : MAX_3D_VERTS, 1, 0, 0);
}

static void cmd_draw_windows(VkCommandBuffer cb, const VkWindowLayer *win) {
    const float out_w = (float)g_extent.width, out_h = (float)g_extent.height;
    const Push2D pc = {
        .rect = { win->x0 / out_w * 2.0f - 1.0f, win->y0 / out_h * 2.0f - 1.0f,
                  win->x1 / out_w * 2.0f - 1.0f, win->y1 / out_h * 2.0f - 1.0f },
        .params0 = { (float)win->w, (float)win->h, out_w, out_h },
        .params1 = { (float)win->filter, 0.0f, 1.0f, 0.0f }, /* the last one: not the HUD */
    };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe_overlay);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pl_2d, 0, 1, &g_ds_windows, 0, NULL);
    vkCmdPushConstants(cb, g_pl_2d, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cb, 4, 1, 0, 0);
}

void vk_renderer_present_3d(const VkScene3D *scene,
                            const uint32_t *hud_argb, int hud_w, int hud_h,
                            const VkWindowLayer *windows, const VkPresentParams *p) {
    if (!g_ready || !scene) return;
    note_atlas_changes(scene);
    if (hud_argb && hud_w > 0 && hud_h > 0) {
        ensure_dyntex(&g_tex_2d, hud_w, hud_h, g_ds_2d, g_samp_linear);
    }
    if (windows && !ensure_dyntex(&g_tex_windows, windows->w, windows->h, g_ds_windows, g_samp_nearest)) windows = NULL;

    uint32_t img_idx = 0;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (!begin_frame(&img_idx, &cb)) return;

    if (hud_argb && g_tex_2d.valid) {
        cmd_upload_dyntex(cb, &g_tex_2d, hud_argb);
    }
    if (windows) cmd_upload_dyntex(cb, &g_tex_windows, windows->argb);

    Frame3D *f = &g_frame3d[g_frame];
    cmd_upload_3d(cb, f, scene);

    VkClearValue clear = {0};
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rpbi.renderPass = g_rp;
    rpbi.framebuffer = g_fbs[img_idx];
    rpbi.renderArea.extent = g_extent;
    rpbi.clearValueCount = 1; rpbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    cmd_draw_3d(cb, f, scene, g_extent);

    /* Composite transparent HUD / borderless portraits / compass / fixation dot */
    if (hud_argb && g_tex_2d.valid) {
        Push2D pc2;
        pc2.rect[0] = -1.0f; pc2.rect[1] = -1.0f; pc2.rect[2] = 1.0f; pc2.rect[3] = 1.0f;
        pc2.params0[0] = (float)hud_w; pc2.params0[1] = (float)hud_h;
        pc2.params0[2] = (float)g_extent.width; pc2.params0[3] = (float)g_extent.height;
        pc2.params1[0] = 0.0f; pc2.params1[1] = 0.0f; pc2.params1[2] = 1.0f; pc2.params1[3] = 1.0f;
        pc2.params2[0] = p ? p->comfort_vig : 0.0f;
        pc2.params2[1] = (p && p->show_fixation_dot) ? 1.0f : 0.0f;
        pc2.params2[2] = (p && p->show_compass) ? 1.0f : 0.0f;
        pc2.params2[3] = p ? p->yaw_norm : 0.0f;

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe_overlay);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pl_2d, 0, 1, &g_ds_2d, 0, NULL);
        vkCmdPushConstants(cb, g_pl_2d, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc2), &pc2);
        vkCmdDraw(cb, 4, 1, 0, 0);
    }
    if (windows) cmd_draw_windows(cb, windows);

    vkCmdEndRenderPass(cb);
    end_frame(img_idx, cb);
}

bool vk_renderer_render_3d_offscreen(const VkScene3D *scene, int w, int h, uint32_t *out) {
    if (!g_ready || !scene || w <= 0 || h <= 0) return false;
    note_atlas_changes(scene);
    vkDeviceWaitIdle(g_dev);

    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = g_swap_fmt;
    ici.extent.width = (uint32_t)w; ici.extent.height = (uint32_t)h; ici.extent.depth = 1;
    ici.mipLevels = 1; ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory buf_mem = VK_NULL_HANDLE; void *map = NULL;
    bool ok = false;
    size_t n = (size_t)w * (size_t)h;
    if (vkCreateImage(g_dev, &ici, NULL, &img) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g_dev, img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(g_dev, &mai, NULL, &mem) != VK_SUCCESS) goto done;
    vkBindImageMemory(g_dev, img, mem, 0);

    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vci.image = img; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = g_swap_fmt;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1; vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g_dev, &vci, NULL, &view) != VK_SUCCESS) goto done;
    VkFramebufferCreateInfo fci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fci.renderPass = g_rp_offscreen;
    fci.attachmentCount = 1; fci.pAttachments = &view;
    fci.width = (uint32_t)w; fci.height = (uint32_t)h; fci.layers = 1;
    if (vkCreateFramebuffer(g_dev, &fci, NULL, &fb) != VK_SUCCESS) goto done;
    if (!create_host_buffer(n * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buf, &buf_mem, &map)) goto done;

    VkCommandBuffer cb = begin_oneshot();
    Frame3D *f = &g_frame3d[MAX_FRAMES_IN_FLIGHT];
    cmd_upload_3d(cb, f, scene);
    VkClearValue clear = {0};
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rpbi.renderPass = g_rp_offscreen;
    rpbi.framebuffer = fb;
    rpbi.renderArea.extent.width = (uint32_t)w; rpbi.renderArea.extent.height = (uint32_t)h;
    rpbi.clearValueCount = 1; rpbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    cmd_draw_3d(cb, f, scene, rpbi.renderArea.extent);
    vkCmdEndRenderPass(cb);
    cmd_img_barrier(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy reg = {0};
    reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    reg.imageSubresource.layerCount = 1;
    reg.imageExtent.width = (uint32_t)w; reg.imageExtent.height = (uint32_t)h; reg.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &reg);
    end_oneshot(cb);

    memcpy(out, map, n * 4u);
    if (g_swap_fmt == VK_FORMAT_R8G8B8A8_UNORM || g_swap_fmt == VK_FORMAT_R8G8B8A8_SRGB) {
        for (size_t i = 0; i < n; i++) {
            out[i] = (out[i] & 0xFF00FF00u) | ((out[i] & 0xFFu) << 16) | ((out[i] >> 16) & 0xFFu);
        }
    }
    ok = true;
done:
    if (buf) vkDestroyBuffer(g_dev, buf, NULL);
    if (buf_mem) vkFreeMemory(g_dev, buf_mem, NULL);
    if (fb) vkDestroyFramebuffer(g_dev, fb, NULL);
    if (view) vkDestroyImageView(g_dev, view, NULL);
    vkDestroyImage(g_dev, img, NULL);
    if (mem) vkFreeMemory(g_dev, mem, NULL);
    return ok;
}
