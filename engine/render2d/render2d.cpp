// Vulkan 2D sprite renderer. See render2d.h.
#include "render2d/render2d.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <string>

#include "core/log.h"
#include "core/paths.h"
#include "d3/graphics/vk_context.h"
#include "render2d/image_io.h"
#include "text/font.h"
#include "sprite_frag.h"
#include "sprite_vert.h"

namespace d3 {

namespace {

constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t kMaxTextures = 512;

struct GpuInst {
  float pos_rot[4];
  float size[4];
  float color[4];
  float uv[4];
};

struct PushConstants {
  float cam[4];
  float scale[4];
};

}  // namespace

struct Renderer2D::Impl {
  gfx::Context ctx;
  bool ctx_ok = false;
  bool validation = false;

  // Window path.
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  VkFormat sc_format = VK_FORMAT_UNDEFINED;
  VkExtent2D sc_extent{};
  std::vector<VkImage> sc_images;
  std::vector<VkSemaphore> sc_rendered;  // per swapchain image
  VkSemaphore acquired = VK_NULL_HANDLE;
  bool sc_dirty = true;
  bool fail_next_frame = false;  // debug_fail_next_frame()
  bool fail_always = false;      // debug_lose_device()
  // The drawable size the swapchain was last built for. The surface may impose a
  // different extent (Android rotation, DPI scaling); comparing against what was
  // asked, not what was given, avoids rebuilding the swapchain on every frame.
  int sc_asked_w = 0, sc_asked_h = 0;

  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  bool vsync = true;
  VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;

  // Frame timing (window path): 3 timestamps per frame (start, after pre-passes, end).
  VkQueryPool queries = VK_NULL_HANDLE;
  bool queries_pending = false;
  Renderer2D::FrameStats stats;

  void fetch_queries() {
    if (!queries || !queries_pending) return;
    std::uint64_t ts[3] = {};
    if (vkGetQueryPoolResults(ctx.device, queries, 0, 3, sizeof ts, ts, sizeof(std::uint64_t),
                              VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
      return;
    const double k = double(ctx.timestampPeriod) * 1e-6;
    stats.gpu_ms = double(ts[2] - ts[0]) * k;
    stats.gpu_pre_ms = double(ts[1] - ts[0]) * k;
    queries_pending = false;
  }

  // Offscreen target.
  gfx::Image color;
  VkFramebuffer fb = VK_NULL_HANDLE;
  VkBuffer readback = VK_NULL_HANDLE;
  VmaAllocation readback_alloc = nullptr;
  void* readback_ptr = nullptr;
  VkDeviceSize readback_size = 0;

  VkRenderPass rp = VK_NULL_HANDLE;
  VkDescriptorSetLayout dsl_inst = VK_NULL_HANDLE, dsl_tex = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipe_alpha = VK_NULL_HANDLE, pipe_add = VK_NULL_HANDLE;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  VkDescriptorSet set_inst = VK_NULL_HANDLE;
  VkSampler sampler = VK_NULL_HANDLE;
  VkSampler sampler_nearest = VK_NULL_HANDLE;  // textures whose key starts with "pixel:" (cell worlds)
  gfx::Buffer inst_buf;
  VkDeviceSize inst_capacity = 0;

  struct Tex {
    gfx::Image img;  // empty for an external view
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkImageView external = VK_NULL_HANDLE;
    std::uint64_t bytes = 0;  // counted against tex_budget (owned images only)
  };
  std::map<std::string, Tex> textures;
  // Images that failed to load: name -> lookup counter at the time. Kept apart from
  // `textures` so that missing files never use up texture slots, bounded, and
  // retried after a while (the file may have been added since).
  std::map<std::string, std::uint64_t> missing;
  std::uint64_t tex_lookups = 0;
  std::uint64_t tex_bytes = 0;
  std::uint64_t tex_budget = Renderer2D::kDefaultTextureBudget;
  std::string tex_error;
  std::map<std::string, std::function<void(VkCommandBuffer)>> pre_passes;

  std::filesystem::path* asset_root = nullptr;

  // ---------------------------------------------------------------------------
  bool init_common(std::string& error) {
    VkDevice dev = ctx.device;
    // Render pass: clear, store, end in TRANSFER_SRC (readback or blit).
    VkAttachmentDescription att{};
    att.format = kColorFormat;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1;
    rpi.pAttachments = &att;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sub;
    rpi.dependencyCount = 2;
    rpi.pDependencies = deps;
    if (vkCreateRenderPass(dev, &rpi, nullptr, &rp) != VK_SUCCESS) {
      error = "vkCreateRenderPass failed";
      return false;
    }

    VkDescriptorSetLayoutBinding b0{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 1;
    dli.pBindings = &b0;
    vkCreateDescriptorSetLayout(dev, &dli, nullptr, &dsl_inst);
    VkDescriptorSetLayoutBinding b1{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                    nullptr};
    dli.pBindings = &b1;
    vkCreateDescriptorSetLayout(dev, &dli, nullptr, &dsl_tex);

    VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(PushConstants)};
    VkDescriptorSetLayout sets[2] = {dsl_inst, dsl_tex};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(dev, &pli, nullptr, &layout);

    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
                                     {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextures}};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpi.maxSets = kMaxTextures + 1;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = sizes;
    vkCreateDescriptorPool(dev, &dpi, nullptr, &pool);
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = pool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &dsl_inst;
    vkAllocateDescriptorSets(dev, &dai, &set_inst);

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = 0.0f;
    vkCreateSampler(dev, &si, nullptr, &sampler);
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    vkCreateSampler(dev, &si, nullptr, &sampler_nearest);

    if (!create_pipelines(error)) return false;

    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = ctx.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    vkAllocateCommandBuffers(dev, &ai, &cmd);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(dev, &fci, nullptr, &fence);
    if (ctx.timestamps) {
      VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
      qi.queryCount = 3;
      if (vkCreateQueryPool(dev, &qi, nullptr, &queries) != VK_SUCCESS) queries = VK_NULL_HANDLE;
    }

    ensure_instances(256);
    make_builtin_textures();
    return true;
  }

  bool create_pipelines(std::string& error) {
    VkDevice dev = ctx.device;
    VkShaderModule vs = ctx.shaderModule(sprite_vert, sizeof(sprite_vert));
    VkShaderModule fs = ctx.shaderModule(sprite_frag, sizeof(sprite_frag));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                         VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &ds;
    gp.layout = layout;
    gp.renderPass = rp;
    gp.subpass = 0;
    VkResult r1 = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe_alpha);
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;  // additive (light)
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    VkResult r2 = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe_add);
    vkDestroyShaderModule(dev, vs, nullptr);
    vkDestroyShaderModule(dev, fs, nullptr);
    if (r1 != VK_SUCCESS || r2 != VK_SUCCESS) {
      error = "vkCreateGraphicsPipelines failed";
      return false;
    }
    return true;
  }

  void ensure_instances(std::size_t count) {
    const VkDeviceSize need = std::max<VkDeviceSize>(count, 1) * sizeof(GpuInst);
    if (need <= inst_capacity) return;
    VkDeviceSize cap = std::max<VkDeviceSize>(inst_capacity * 2, need);
    if (inst_buf.buffer) ctx.destroyBuffer(inst_buf);
    inst_buf = ctx.createBuffer(cap, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    inst_capacity = cap;
    VkDescriptorBufferInfo bi{inst_buf.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set_inst;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &bi;
    vkUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
  }

  VkDescriptorSet alloc_tex_set(VkImageView view, VkImageLayout image_layout) {
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = pool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &dsl_tex;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(ctx.device, &dai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    write_tex_set(set, view, image_layout);
    return set;
  }

  void write_tex_set(VkDescriptorSet set, VkImageView view, VkImageLayout image_layout) {
    VkDescriptorImageInfo ii{sampler, view, image_layout};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = set;
    wr.dstBinding = 0;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &ii;
    vkUpdateDescriptorSets(ctx.device, 1, &wr, 0, nullptr);
  }

  void drop_texture(std::map<std::string, Tex>::iterator it) {
    if (it->second.set) vkFreeDescriptorSets(ctx.device, pool, 1, &it->second.set);
    if (it->second.img.image) ctx.destroyImage(it->second.img);
    tex_bytes -= std::min(tex_bytes, it->second.bytes);
    textures.erase(it);
  }

  // Records the pending pre-passes (and the barrier that makes their writes visible to the sprite pass).
  void run_pre_passes() {
    if (pre_passes.empty()) return;
    auto passes = std::move(pre_passes);
    pre_passes.clear();
    for (auto& [key, fn] : passes)
      if (fn) fn(cmd);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  }

  // vkQueueSubmit failed after the frame fence was reset: nothing will ever signal
  // it, so the next vkWaitForFences(UINT64_MAX) would hang forever. Replace it with
  // a signaled one. A semaphore the failed submit was meant to consume (the
  // swapchain "acquired" one) stays signaled and must be replaced too.
  void recover_after_failed_submit(VkResult r, bool replace_acquired) {
    Log::error("render2d: vkQueueSubmit failed ({}); frame dropped", int(r));
    if (fence) vkDestroyFence(ctx.device, fence, nullptr);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    fence = VK_NULL_HANDLE;
    vkCreateFence(ctx.device, &fci, nullptr, &fence);
    if (replace_acquired) {
      if (acquired) vkDestroySemaphore(ctx.device, acquired, nullptr);
      VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      acquired = VK_NULL_HANDLE;
      vkCreateSemaphore(ctx.device, &sci, nullptr, &acquired);
      sc_dirty = true;  // the acquired image was never presented: start over with a new swapchain
    }
  }

  // D3 Graphics aborts the process when an allocation fails (D3_VK_CHECK), so ask
  // first: is there a memory heap with room for `bytes` (and some headroom)?
  bool memory_fits(std::uint64_t bytes) const {
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(ctx.allocator, budgets);
    const VkPhysicalDeviceMemoryProperties* mp = nullptr;
    vmaGetMemoryProperties(ctx.allocator, &mp);
    std::uint64_t best = 0;
    for (uint32_t i = 0; mp && i < mp->memoryHeapCount; ++i)
      if (budgets[i].budget > budgets[i].usage) best = std::max<std::uint64_t>(best, budgets[i].budget - budgets[i].usage);
    return bytes <= best - best / 8;
  }

  // Loads every image the frame needs before the frame is recorded: an upload waits
  // for the GPU queue, which must not happen in the middle of building a frame.
  // A key with a pending pre-pass (the GPU light image, "light:g2d") is not a file: the
  // pre-pass sets it just before the sprite pass, so it is skipped here (on the first
  // light frame it would otherwise be looked up on disk, warned about and drawn white).
  void prewarm_textures(const Frame2D& frame) {
    for (const SpriteDraw& s : frame.sprites)
      if (!pre_passes.contains(s.image)) texture_for(s.image);
    for (const SpriteDraw& s : frame.ui)
      if (!pre_passes.contains(s.image)) texture_for(s.image);
  }

  Tex* add_texture(const std::string& key, int w, int h, const std::vector<std::uint8_t>& rgba) {
    if (textures.size() >= kMaxTextures) {
      tex_error = "too many textures (max " + std::to_string(kMaxTextures) + ")";
      return nullptr;
    }
    const std::uint64_t need = std::uint64_t(w) * std::uint64_t(h) * 4;
    if (need > tex_budget || tex_bytes > tex_budget - need) {
      tex_error = std::format("texture memory budget exceeded: '{}' needs {:.1f} MB, {:.1f} of {:.1f} MB in use", key,
                              double(need) / 1048576.0, double(tex_bytes) / 1048576.0, double(tex_budget) / 1048576.0);
      Log::error("render2d: {}", tex_error);
      return nullptr;
    }
    if (!memory_fits(need)) {
      tex_error = std::format("not enough graphics memory for '{}' ({:.1f} MB)", key, double(need) / 1048576.0);
      Log::error("render2d: {}", tex_error);
      return nullptr;
    }
    Tex t;
    t.bytes = need;
    t.img = ctx.createImage(uint32_t(w), uint32_t(h), kColorFormat,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    ctx.uploadImage(t.img, rgba.data(), rgba.size(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = pool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &dsl_tex;
    if (vkAllocateDescriptorSets(ctx.device, &dai, &t.set) != VK_SUCCESS) {
      ctx.destroyImage(t.img);
      tex_error = "out of texture descriptor sets";
      return nullptr;
    }
    VkDescriptorImageInfo ii{key.starts_with("pixel:") ? sampler_nearest : sampler, t.img.view,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = t.set;
    wr.dstBinding = 0;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &ii;
    vkUpdateDescriptorSets(ctx.device, 1, &wr, 0, nullptr);
    tex_bytes += need;
    return &textures.emplace(key, t).first->second;
  }

  void make_builtin_textures() {
    add_texture("", 1, 1, {255, 255, 255, 255});
    const int N = 64;
    std::vector<std::uint8_t> glow(N * N * 4), circle(N * N * 4), beam(4 * N * 4);
    for (int y = 0; y < N; ++y)
      for (int x = 0; x < N; ++x) {
        const float dx = (x + 0.5f) / N * 2 - 1, dy = (y + 0.5f) / N * 2 - 1;
        const float r = std::sqrt(dx * dx + dy * dy);
        const float g = std::clamp(1.0f - r, 0.0f, 1.0f);
        const float c = std::clamp((1.0f - r) * N * 0.5f, 0.0f, 1.0f);  // ~1 px antialiased edge
        const int i = (y * N + x) * 4;
        glow[i] = glow[i + 1] = glow[i + 2] = 255;
        glow[i + 3] = std::uint8_t(std::lround(255.0f * g * g));
        circle[i] = circle[i + 1] = circle[i + 2] = 255;
        circle[i + 3] = std::uint8_t(std::lround(255.0f * c));
      }
    for (int y = 0; y < N; ++y)
      for (int x = 0; x < 4; ++x) {
        const float v = (y + 0.5f) / N * 2 - 1;
        const int i = (y * 4 + x) * 4;
        beam[i] = beam[i + 1] = beam[i + 2] = 255;
        beam[i + 3] = std::uint8_t(std::lround(255.0f * std::exp(-v * v * 4.0f) * (1.0f - v * v)));
      }
    add_texture("builtin:glow", N, N, glow);
    add_texture("builtin:circle", N, N, circle);
    add_texture("builtin:beam", 4, N, beam);
  }

  Tex* texture_for(const std::string& image) {
    auto it = textures.find(image);
    if (it != textures.end()) return it->second.set ? &it->second : &textures.at("");
    constexpr std::uint64_t kRetryAfterLookups = 20000;
    constexpr std::size_t kMaxMissing = 1024;
    ++tex_lookups;
    if (auto miss = missing.find(image); miss != missing.end()) {
      if (tex_lookups - miss->second < kRetryAfterLookups) return &textures.at("");
      missing.erase(miss);  // try the file again
    }
    // Load from the project folder; failures map to white (and are remembered).
    std::filesystem::path full;
    std::string err;
    int w = 0, h = 0;
    std::vector<std::uint8_t> px;
    if (std::string font; text::is_font_texture_key(image, font)) {  // a glyph atlas (engine/text)
      if (const text::FontAtlas* f = text::font_by_name(font, asset_root ? *asset_root : std::filesystem::path(), err)) {
        if (Tex* t = add_texture(image, f->width(), f->height(), f->rgba())) return t;
        err = tex_error;
      }
    } else if (asset_root && !asset_root->empty() && resolve_inside(*asset_root, image, full, err) &&
        load_image_rgba8(full, w, h, px, err)) {
      if (Tex* t = add_texture(image, w, h, px)) return t;
      err = tex_error;
    }
    Log::warn("render2d: sprite image '{}' not loaded ({}); drawing white", image, err);
    if (missing.size() >= kMaxMissing) missing.clear();
    missing.emplace(image, tex_lookups);
    return &textures.at("");
  }

  void ensure_target(int W, int H) {
    if (color.image && int(color.width) == W && int(color.height) == H) return;
    if (fb) vkDestroyFramebuffer(ctx.device, fb, nullptr);
    if (color.image) ctx.destroyImage(color);
    color = ctx.createImage(uint32_t(W), uint32_t(H), kColorFormat,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            VK_IMAGE_ASPECT_COLOR_BIT);
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = rp;
    fi.attachmentCount = 1;
    fi.pAttachments = &color.view;
    fi.width = uint32_t(W);
    fi.height = uint32_t(H);
    fi.layers = 1;
    vkCreateFramebuffer(ctx.device, &fi, nullptr, &fb);
  }

  // Records the sprite pass into cmd; the target ends in TRANSFER_SRC_OPTIMAL.
  // World sprites (sorted by layer, camera view), then the UI list (screen pixels, in order).
  void record_pass(const Frame2D& frame, int W, int H) {
    // Sort by layer (stable: equal layers keep submission order).
    std::vector<const SpriteDraw*> order;
    order.reserve(frame.sprites.size() + frame.ui.size());
    for (const SpriteDraw& s : frame.sprites) order.push_back(&s);
    std::stable_sort(order.begin(), order.end(),
                     [](const SpriteDraw* a, const SpriteDraw* b) { return a->layer < b->layer; });
    const std::size_t n_world = order.size();
    for (const SpriteDraw& s : frame.ui) order.push_back(&s);

    std::vector<Tex*> tex(order.size());
    for (std::size_t i = 0; i < order.size(); ++i) tex[i] = texture_for(order[i]->image);

    ensure_instances(order.size());
    auto* out = static_cast<GpuInst*>(inst_buf.mapped);
    for (std::size_t i = 0; i < order.size(); ++i) {
      const SpriteDraw& s = *order[i];
      // UI quads live in Y-down pixels: a negative height keeps their images upright.
      const float h = i < n_world ? s.size.y : -s.size.y;
      out[i] = GpuInst{{s.pos.x, s.pos.y, s.rot, s.sdf ? s.sdf_bold : 0.0f},
                       {s.size.x, h, s.sdf ? 1.0f : 0.0f, s.sdf ? s.sdf_soft : 0.0f},
                       {s.color.x, s.color.y, s.color.z, s.color.w},
                       {s.uv.x, s.uv.y, s.uv.z, s.uv.w}};
    }
    if (!order.empty()) vmaFlushAllocation(ctx.allocator, inst_buf.alloc, 0, VK_WHOLE_SIZE);

    VkClearValue clear{};
    clear.color = {{frame.clear.x, frame.clear.y, frame.clear.z, frame.clear.w}};
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = rp;
    bi.framebuffer = fb;
    bi.renderArea = {{0, 0}, {uint32_t(W), uint32_t(H)}};
    bi.clearValueCount = 1;
    bi.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vpt{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {uint32_t(W), uint32_t(H)}};
    vkCmdSetViewport(cmd, 0, 1, &vpt);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    stats.draws = 0;
    if (!order.empty()) {
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set_inst, 0, nullptr);
      VkPipeline bound = VK_NULL_HANDLE;
      Tex* bound_tex = nullptr;
      auto draw_range = [&](std::size_t from, std::size_t to, const PushConstants& pc) {
        if (from >= to) return;
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, &pc);
        std::size_t i = from;
        while (i < to) {
          std::size_t j = i + 1;
          while (j < to && tex[j] == tex[i] && order[j]->blend == order[i]->blend) ++j;
          VkPipeline p = order[i]->blend == Blend2D::Add ? pipe_add : pipe_alpha;
          if (p != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            bound = p;
          }
          if (tex[i] != bound_tex) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &tex[i]->set, 0, nullptr);
            bound_tex = tex[i];
          }
          vkCmdDraw(cmd, 6, uint32_t(j - i), 0, uint32_t(i));
          ++stats.draws;
          i = j;
        }
      };
      const View2D& v = frame.view;
      const float vh = v.view_height > 1e-6f ? v.view_height : 10.0f;
      const float vw = vh * float(W) / float(H);
      draw_range(0, n_world,
                 PushConstants{{v.center.x, v.center.y, std::cos(-v.rot), std::sin(-v.rot)}, {2.0f / vw, 2.0f / vh, 0, 0}});
      // Screen space: pixel (0,0) top-left -> NDC (-1,-1); Y grows down.
      draw_range(n_world, order.size(),
                 PushConstants{{float(W) * 0.5f, float(H) * 0.5f, 1.0f, 0.0f}, {2.0f / float(W), -2.0f / float(H), 0, 0}});
    }
    vkCmdEndRenderPass(cmd);
  }

  void begin_cmd() {
    vkWaitForFences(ctx.device, 1, &fence, VK_TRUE, UINT64_MAX);
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
  }

  bool ensure_readback(VkDeviceSize size) {
    if (readback && readback_size >= size) return true;
    if (readback) vmaDestroyBuffer(ctx.allocator, readback, readback_alloc);
    readback = VK_NULL_HANDLE;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx.allocator, &bci, &aci, &readback, &readback_alloc, &info) != VK_SUCCESS) {
      readback = VK_NULL_HANDLE;
      return false;
    }
    readback_ptr = info.pMappedData;
    readback_size = size;
    return true;
  }

  // ---- swapchain -------------------------------------------------------------
  void destroy_swapchain() {
    if (!ctx.device) return;
    for (VkSemaphore s : sc_rendered) vkDestroySemaphore(ctx.device, s, nullptr);
    sc_rendered.clear();
    sc_images.clear();
    if (swapchain) vkDestroySwapchainKHR(ctx.device, swapchain, nullptr);
    swapchain = VK_NULL_HANDLE;
  }

  // Returns Skipped while the surface is 0x0 (minimized).
  PresentResult recreate_swapchain(int w, int h) {
    sc_asked_w = w;
    sc_asked_h = h;
    vkDeviceWaitIdle(ctx.device);
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx.physical, surface, &caps) != VK_SUCCESS)
      return PresentResult::Error;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) {
      ext.width = std::clamp(uint32_t(w), caps.minImageExtent.width, caps.maxImageExtent.width);
      ext.height = std::clamp(uint32_t(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (ext.width == 0 || ext.height == 0) return PresentResult::Skipped;  // minimized
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
      Log::error("render2d: the surface does not support TRANSFER_DST images");
      return PresentResult::Error;
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx.physical, surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx.physical, surface, &n, formats.data());
    if (formats.empty()) return PresentResult::Error;
    VkSurfaceFormatKHR chosen = formats[0];
    for (const auto& f : formats)
      if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
          f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        chosen = f;
        break;
      }
    uint32_t count = std::max(2u, caps.minImageCount + 1);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = count;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                          : caps.currentTransform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                            : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    present_mode = VK_PRESENT_MODE_FIFO_KHR;  // always supported
    if (!vsync) {
      uint32_t pm_n = 0;
      vkGetPhysicalDeviceSurfacePresentModesKHR(ctx.physical, surface, &pm_n, nullptr);
      std::vector<VkPresentModeKHR> modes(pm_n);
      vkGetPhysicalDeviceSurfacePresentModesKHR(ctx.physical, surface, &pm_n, modes.data());
      for (VkPresentModeKHR want : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
        if (std::find(modes.begin(), modes.end(), want) != modes.end()) {
          present_mode = want;
          break;
        }
    }
    ci.presentMode = present_mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swapchain;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(ctx.device, &ci, nullptr, &sc) != VK_SUCCESS) return PresentResult::Error;
    destroy_swapchain();
    swapchain = sc;
    sc_format = chosen.format;
    sc_extent = ext;
    vkGetSwapchainImagesKHR(ctx.device, swapchain, &n, nullptr);
    sc_images.resize(n);
    vkGetSwapchainImagesKHR(ctx.device, swapchain, &n, sc_images.data());
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sc_rendered.resize(n);
    for (auto& s : sc_rendered) vkCreateSemaphore(ctx.device, &sci, nullptr, &s);
    // A fresh acquire semaphore: the old one may be left signaled by an abandoned acquire.
    if (acquired) vkDestroySemaphore(ctx.device, acquired, nullptr);
    vkCreateSemaphore(ctx.device, &sci, nullptr, &acquired);
    if (!ctx.formatSupports(sc_format, VK_FORMAT_FEATURE_BLIT_DST_BIT))
      Log::warn("render2d: swapchain format {} may not support blits", int(sc_format));
    sc_dirty = false;
    Log::info("render2d: swapchain {}x{}, {} images", ext.width, ext.height, n);
    return PresentResult::Recreated;
  }

  void destroy_all() {
    if (!ctx_ok) return;
    VkDevice dev = ctx.device;
    vkDeviceWaitIdle(dev);
    for (auto& [k, t] : textures)
      if (t.img.image) ctx.destroyImage(t.img);
    textures.clear();
    tex_bytes = 0;
    pre_passes.clear();
    if (inst_buf.buffer) ctx.destroyBuffer(inst_buf);
    if (readback) vmaDestroyBuffer(ctx.allocator, readback, readback_alloc);
    readback = VK_NULL_HANDLE;
    if (fb) vkDestroyFramebuffer(dev, fb, nullptr);
    if (color.image) ctx.destroyImage(color);
    destroy_swapchain();
    if (acquired) vkDestroySemaphore(dev, acquired, nullptr);
    if (fence) vkDestroyFence(dev, fence, nullptr);
    if (queries) vkDestroyQueryPool(dev, queries, nullptr);
    queries = VK_NULL_HANDLE;
    queries_pending = false;
    if (cmd) vkFreeCommandBuffers(dev, ctx.pool, 1, &cmd);
    if (pipe_alpha) vkDestroyPipeline(dev, pipe_alpha, nullptr);
    if (pipe_add) vkDestroyPipeline(dev, pipe_add, nullptr);
    if (layout) vkDestroyPipelineLayout(dev, layout, nullptr);
    if (dsl_inst) vkDestroyDescriptorSetLayout(dev, dsl_inst, nullptr);
    if (dsl_tex) vkDestroyDescriptorSetLayout(dev, dsl_tex, nullptr);
    if (pool) vkDestroyDescriptorPool(dev, pool, nullptr);
    if (sampler) vkDestroySampler(dev, sampler, nullptr);
    if (sampler_nearest) vkDestroySampler(dev, sampler_nearest, nullptr);
    if (rp) vkDestroyRenderPass(dev, rp, nullptr);
    if (surface) vkDestroySurfaceKHR(ctx.instance, surface, nullptr);
    ctx.shutdown();
    ctx_ok = false;
  }
};

Renderer2D::Renderer2D() : impl_(std::make_unique<Impl>()) { impl_->asset_root = &asset_root_; }
Renderer2D::~Renderer2D() { shutdown(); }

gfx::Context& Renderer2D::context() { return impl_->ctx; }

void Renderer2D::set_vsync(bool on) {
  if (impl_->vsync == on) return;
  impl_->vsync = on;
  impl_->sc_dirty = true;
}

const char* Renderer2D::present_mode_name() const {
  switch (impl_->present_mode) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE (no vsync)";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX (no tearing, no vsync wait)";
    default: return "FIFO (vsync)";
  }
}

const Renderer2D::FrameStats& Renderer2D::frame_stats() const { return impl_->stats; }

void Renderer2D::debug_fail_next_frame() { impl_->fail_next_frame = true; }
void Renderer2D::debug_lose_device() { impl_->fail_always = true; }

void Renderer2D::set_texture_budget(std::uint64_t bytes) { impl_->tex_budget = bytes; }
std::uint64_t Renderer2D::texture_budget() const { return impl_->tex_budget; }
std::uint64_t Renderer2D::texture_bytes() const { return impl_->tex_bytes; }
const std::string& Renderer2D::last_texture_error() const { return impl_->tex_error; }

bool Renderer2D::set_texture_rgba(const std::string& key, int w, int h, const std::vector<std::uint8_t>& rgba) try {
  if (!ready_ || key.empty() || w <= 0 || h <= 0 || w > 16384 || h > 16384 ||
      rgba.size() < size_t(w) * size_t(h) * 4)
    return false;
  Impl& m = *impl_;
  vkWaitForFences(m.ctx.device, 1, &m.fence, VK_TRUE, UINT64_MAX);  // the last frame may sample it
  auto it = m.textures.find(key);
  if (it != m.textures.end() && it->second.img.image && int(it->second.img.width) == w &&
      int(it->second.img.height) == h) {
    m.ctx.uploadImage(it->second.img, rgba.data(), size_t(w) * size_t(h) * 4, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return true;
  }
  if (it != m.textures.end()) m.drop_texture(it);
  return m.add_texture(key, w, h, rgba) != nullptr;
} catch (const std::exception& e) {
  // D3 Graphics reports a failed Vulkan call (out of memory, device lost) by throwing.
  Log::error("render2d: {}; the frame is dropped", e.what());
  return false;
}

bool Renderer2D::update_texture_region(const std::string& key, int x, int y, int w, int h,
                                       const std::uint8_t* rgba) try {
  if (!ready_ || !rgba || w <= 0 || h <= 0 || x < 0 || y < 0) return false;
  Impl& m = *impl_;
  auto it = m.textures.find(key);
  if (it == m.textures.end() || !it->second.img.image || it->second.external) return false;
  gfx::Image& img = it->second.img;
  if (std::uint32_t(x) + std::uint32_t(w) > img.width || std::uint32_t(y) + std::uint32_t(h) > img.height) return false;
  vkWaitForFences(m.ctx.device, 1, &m.fence, VK_TRUE, UINT64_MAX);  // the last frame may sample it
  const VkDeviceSize size = VkDeviceSize(w) * VkDeviceSize(h) * 4;
  gfx::Buffer staging = m.ctx.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
  std::memcpy(staging.mapped, rgba, size_t(size));
  vmaFlushAllocation(m.ctx.allocator, staging.alloc, 0, VK_WHOLE_SIZE);
  VkCommandBuffer cmd = m.ctx.beginOneShot();
  // From SHADER_READ_ONLY (not UNDEFINED): the rest of the image must survive.
  gfx::imageBarrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageOffset = {x, y, 0};
  region.imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
  vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  gfx::imageBarrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  m.ctx.endOneShot(cmd);
  m.ctx.destroyBuffer(staging);
  return true;
} catch (const std::exception& e) {
  Log::error("render2d: {}; the texture update is dropped", e.what());
  return false;
}

bool Renderer2D::set_texture_view(const std::string& key, VkImageView view, VkImageLayout layout) {
  if (!ready_ || key.empty() || view == VK_NULL_HANDLE) return false;
  Impl& m = *impl_;
  vkWaitForFences(m.ctx.device, 1, &m.fence, VK_TRUE, UINT64_MAX);  // the last frame may sample the old set
  auto it = m.textures.find(key);
  if (it != m.textures.end() && it->second.external == view) return true;
  if (it != m.textures.end() && it->second.external && it->second.set) {
    m.write_tex_set(it->second.set, view, layout);
    it->second.external = view;
    return true;
  }
  if (it != m.textures.end()) m.drop_texture(it);
  if (m.textures.size() >= kMaxTextures) return false;
  Impl::Tex t;
  t.set = m.alloc_tex_set(view, layout);
  if (!t.set) return false;
  t.external = view;
  m.textures.emplace(key, t);
  return true;
}

void Renderer2D::set_pre_pass(const std::string& key, std::function<void(VkCommandBuffer)> record) {
  if (!impl_) return;
  if (record) impl_->pre_passes[key] = std::move(record);
  else impl_->pre_passes.erase(key);
}
std::uint32_t Renderer2D::validation_errors() { return gfx::validationErrorCount(); }
std::uint32_t Renderer2D::validation_warnings() { return gfx::validationWarningCount(); }

bool Renderer2D::init_headless(bool validation, std::string& error) {
  shutdown();
  Impl& m = *impl_;
  gfx::ContextDesc desc;
  desc.validation = validation;
  desc.needSwapchain = false;
  if (!m.ctx.init(desc)) {
    error = "no usable Vulkan 1.1 device (driver or software Vulkan such as lavapipe required)";
    m.ctx.shutdown();
    return false;
  }
  m.ctx_ok = true;
  if (!m.ctx.selectQueue(VK_NULL_HANDLE)) {
    error = "no graphics queue";
    shutdown();
    return false;
  }
  if (!m.init_common(error)) {
    shutdown();
    return false;
  }
  ready_ = true;
  return true;
}

bool Renderer2D::init_window(const std::vector<const char*>& instance_extensions,
                             const std::function<VkSurfaceKHR(VkInstance)>& make_surface, bool validation,
                             std::string& error) {
  shutdown();
  Impl& m = *impl_;
  gfx::ContextDesc desc;
  desc.validation = validation;
  desc.needSwapchain = true;
  desc.instanceExtensions = instance_extensions;
  if (!m.ctx.init(desc)) {
    error = "no usable Vulkan 1.1 device";
    m.ctx.shutdown();
    return false;
  }
  m.ctx_ok = true;
  m.surface = make_surface(m.ctx.instance);
  if (!m.surface) {
    error = "cannot create a Vulkan surface for the window";
    shutdown();
    return false;
  }
  if (!m.ctx.selectQueue(m.surface)) {
    error = "no graphics+present queue";
    shutdown();
    return false;
  }
  if (!m.init_common(error)) {
    shutdown();
    return false;
  }
  ready_ = true;
  return true;
}

void Renderer2D::shutdown() {
  if (impl_) {
    impl_->destroy_all();
    // Start from a clean slate: destroy_all releases the Vulkan objects but leaves their
    // handles and sizes behind, and a second init on that state used freed objects.
    const std::uint64_t budget = impl_->tex_budget;
    impl_ = std::make_unique<Impl>();
    impl_->asset_root = &asset_root_;
    impl_->tex_budget = budget;
  }
  ready_ = false;
  lost_ = false;
  surface_lost_ = false;
  failures_ = 0;
}

bool Renderer2D::render_offscreen(const Frame2D& frame, int width, int height, std::vector<std::uint8_t>& rgba) try {
  if (!ready_ || width <= 0 || height <= 0 || width > 16384 || height > 16384) return false;
  Impl& m = *impl_;
  const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 4;
  if (!m.ensure_readback(bytes)) return false;
  vkWaitForFences(m.ctx.device, 1, &m.fence, VK_TRUE, UINT64_MAX);
  if (!(m.color.image && int(m.color.width) == width && int(m.color.height) == height) && !m.memory_fits(bytes)) {
    Log::error("render2d: not enough graphics memory for a {}x{} frame", width, height);
    return false;
  }
  m.prewarm_textures(frame);
  m.ensure_target(width, height);
  m.begin_cmd();
  if (m.fail_always) {
    lost_ = true;
    gfx::fatal("injected device loss (debug_lose_device)");
  }
  if (m.fail_next_frame) {
    m.fail_next_frame = false;
    gfx::fatal("injected failure (debug_fail_next_frame)");
  }
  if (m.queries) {
    vkCmdResetQueryPool(m.cmd, m.queries, 0, 3);
    vkCmdWriteTimestamp(m.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m.queries, 0);
  }
  m.run_pre_passes();
  if (m.queries) vkCmdWriteTimestamp(m.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m.queries, 1);
  m.record_pass(frame, width, height);
  if (m.queries) vkCmdWriteTimestamp(m.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m.queries, 2);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {uint32_t(width), uint32_t(height), 1};
  vkCmdCopyImageToBuffer(m.cmd, m.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m.readback, 1, &region);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(m.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0,
                       nullptr);
  vkEndCommandBuffer(m.cmd);
  vkResetFences(m.ctx.device, 1, &m.fence);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &m.cmd;
  if (const VkResult sr = vkQueueSubmit(m.ctx.queue, 1, &si, m.fence); sr != VK_SUCCESS) {
    m.recover_after_failed_submit(sr, false);
    lost_ = lost_ || sr == VK_ERROR_DEVICE_LOST;
    ++failures_;
    return false;
  }
  if (const VkResult wr = vkWaitForFences(m.ctx.device, 1, &m.fence, VK_TRUE, UINT64_MAX); wr != VK_SUCCESS) {
    lost_ = lost_ || wr == VK_ERROR_DEVICE_LOST;
    ++failures_;
    return false;
  }
  failures_ = 0;
  if (m.queries) {  // this frame's GPU time (the wait above means it is complete)
    m.queries_pending = true;
    m.fetch_queries();
  }
  vmaInvalidateAllocation(m.ctx.allocator, m.readback_alloc, 0, VK_WHOLE_SIZE);
  rgba.resize(size_t(bytes));
  std::memcpy(rgba.data(), m.readback_ptr, size_t(bytes));
  return true;
} catch (const std::exception& e) {
  // D3 Graphics reports a failed Vulkan call (out of memory, device lost) by throwing.
  Log::error("render2d: {}; the frame is dropped", e.what());
  ++failures_;
  return false;
}

Renderer2D::PresentResult Renderer2D::present(const Frame2D& frame, int dw, int dh) try {
  if (!ready_ || !impl_->surface) return PresentResult::Error;
  Impl& m = *impl_;
  if (dw <= 0 || dh <= 0) return PresentResult::Skipped;  // minimized: touch nothing
  if (!m.swapchain || m.sc_dirty || m.sc_asked_w != dw || m.sc_asked_h != dh) {
    const PresentResult r = m.recreate_swapchain(dw, dh);
    if (r == PresentResult::Error) ++failures_;  // e.g. the surface is gone: counts toward a restart
    if (r != PresentResult::Recreated) return r;
  }
  using clk = std::chrono::steady_clock;
  const auto ms = [](clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  const auto t0 = clk::now();
  vkWaitForFences(m.ctx.device, 1, &m.fence, VK_TRUE, UINT64_MAX);
  m.fetch_queries();  // the previous frame has completed
  uint32_t index = 0;
  VkResult ar = vkAcquireNextImageKHR(m.ctx.device, m.swapchain, UINT64_MAX, m.acquired, VK_NULL_HANDLE, &index);
  if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
    m.sc_dirty = true;
    return PresentResult::Recreated;
  }
  if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
    Log::error("render2d: vkAcquireNextImageKHR failed ({})", int(ar));
    m.sc_dirty = true;
    // A lost surface (Android: the app went to the background) also needs a new renderer + surface.
    surface_lost_ = surface_lost_ || ar == VK_ERROR_SURFACE_LOST_KHR;
    lost_ = lost_ || ar == VK_ERROR_DEVICE_LOST || surface_lost_;
    ++failures_;
    return PresentResult::Error;
  }
  const int W = int(m.sc_extent.width), H = int(m.sc_extent.height);
  m.prewarm_textures(frame);
  m.ensure_target(W, H);
  const auto t1 = clk::now();
  m.begin_cmd();
  if (m.queries) {
    vkCmdResetQueryPool(m.cmd, m.queries, 0, 3);
    vkCmdWriteTimestamp(m.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m.queries, 0);
  }
  m.run_pre_passes();
  if (m.queries) vkCmdWriteTimestamp(m.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m.queries, 1);
  const auto t2 = clk::now();
  m.record_pass(frame, W, H);
  VkImage dst = m.sc_images[index];
  gfx::imageBarrier(m.cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkImageBlit blit{};
  blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  blit.srcOffsets[1] = {W, H, 1};
  blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  blit.dstOffsets[1] = {W, H, 1};
  vkCmdBlitImage(m.cmd, m.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 1, &blit, VK_FILTER_NEAREST);
  gfx::imageBarrier(m.cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  if (m.queries) vkCmdWriteTimestamp(m.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m.queries, 2);
  vkEndCommandBuffer(m.cmd);
  vkResetFences(m.ctx.device, 1, &m.fence);
  VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.waitSemaphoreCount = 1;
  si.pWaitSemaphores = &m.acquired;
  si.pWaitDstStageMask = &wait;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &m.cmd;
  si.signalSemaphoreCount = 1;
  si.pSignalSemaphores = &m.sc_rendered[index];
  if (const VkResult sr = vkQueueSubmit(m.ctx.queue, 1, &si, m.fence); sr != VK_SUCCESS) {
    m.recover_after_failed_submit(sr, true);
    lost_ = lost_ || sr == VK_ERROR_DEVICE_LOST;
    ++failures_;
    return PresentResult::Error;
  }
  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &m.sc_rendered[index];
  pi.swapchainCount = 1;
  pi.pSwapchains = &m.swapchain;
  pi.pImageIndices = &index;
  const VkResult pr = vkQueuePresentKHR(m.ctx.queue, &pi);
  m.queries_pending = m.queries != VK_NULL_HANDLE;
  const auto t3 = clk::now();
  m.stats.cpu_wait_ms = ms(t0, t1);
  m.stats.cpu_pre_ms = ms(t1, t2);
  m.stats.cpu_record_ms = ms(t2, t3);
#ifdef __ANDROID__
  // Identity pre-transform on a rotated display (landscape on a portrait panel) reports SUBOPTIMAL on
  // every present: the compositor rotates. Only OUT_OF_DATE (or a size change) needs a new swapchain.
  const bool suboptimal = false;
#else
  const bool suboptimal = pr == VK_SUBOPTIMAL_KHR || ar == VK_SUBOPTIMAL_KHR;
#endif
  if (pr == VK_ERROR_OUT_OF_DATE_KHR || suboptimal) m.sc_dirty = true;
  else if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) {
    surface_lost_ = surface_lost_ || pr == VK_ERROR_SURFACE_LOST_KHR;
    lost_ = lost_ || pr == VK_ERROR_DEVICE_LOST || surface_lost_;
    ++failures_;
    return PresentResult::Error;
  }
  failures_ = 0;
  return PresentResult::Ok;
} catch (const std::exception& e) {
  // D3 Graphics reports a failed Vulkan call (out of memory, device lost) by throwing.
  Log::error("render2d: {}; the frame is dropped", e.what());
  ++failures_;
  return PresentResult::Error;
}

}  // namespace d3
