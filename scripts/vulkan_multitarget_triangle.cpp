// Isolated multi-target harness: render two color/depth targets and verify both.
#include <vulkan/vulkan.h>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <fstream>
#include <string>

#define CK(x)                                                                  \
  do {                                                                         \
    VkResult r_ = (x);                                                         \
    if (r_ != VK_SUCCESS) {                                                    \
      std::fprintf(stderr, "err %d line %d\n", int(r_), __LINE__);             \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static uint32_t MemType(const VkPhysicalDeviceMemoryProperties& p, uint32_t bits,
                        VkMemoryPropertyFlags flags) {
  for (uint32_t i = 0; i < p.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & flags) == flags) return i;
  return UINT32_MAX;
}

static VkImage Image(VkDevice d, const VkPhysicalDeviceMemoryProperties& p, VkFormat f,
                     VkImageUsageFlags u, VkImageLayout l, VkDeviceMemory* m) {
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D; ci.format = f; ci.extent = {1280, 720, 1};
  ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = u; ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.initialLayout = l;
  VkImage image = VK_NULL_HANDLE;
  if (vkCreateImage(d, &ci, nullptr, &image) != VK_SUCCESS) return VK_NULL_HANDLE;
  VkMemoryRequirements r{}; vkGetImageMemoryRequirements(d, image, &r);
  VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  a.allocationSize = r.size; a.memoryTypeIndex = MemType(p, r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (vkAllocateMemory(d, &a, nullptr, m) != VK_SUCCESS) return VK_NULL_HANDLE;
  if (vkBindImageMemory(d, image, *m, 0) != VK_SUCCESS) return VK_NULL_HANDLE;
  return image;
}

static VkImageView View(VkDevice d, VkImage i, VkFormat f, VkImageAspectFlags a) {
  VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  ci.image = i; ci.viewType = VK_IMAGE_VIEW_TYPE_2D; ci.format = f;
  ci.subresourceRange = {a, 0, 1, 0, 1};
  VkImageView v = VK_NULL_HANDLE; vkCreateImageView(d, &ci, nullptr, &v); return v;
}

int main() {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ii.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE; CK(vkCreateInstance(&ii, nullptr, &instance));
  uint32_t pc = 0; CK(vkEnumeratePhysicalDevices(instance, &pc, nullptr));
  std::vector<VkPhysicalDevice> ps(pc); CK(vkEnumeratePhysicalDevices(instance, &pc, ps.data()));
  VkPhysicalDevice physical = ps[0];
  uint32_t fc = 0; vkGetPhysicalDeviceQueueFamilyProperties(physical, &fc, nullptr);
  std::vector<VkQueueFamilyProperties> fs(fc); vkGetPhysicalDeviceQueueFamilyProperties(physical, &fc, fs.data());
  uint32_t family = UINT32_MAX;
  for (uint32_t i = 0; i < fc; ++i) if (fs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { family = i; break; }
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
  VkDevice device = VK_NULL_HANDLE; CK(vkCreateDevice(physical, &di, nullptr, &device));
  VkQueue queue = VK_NULL_HANDLE; vkGetDeviceQueue(device, family, 0, &queue);
  VkPhysicalDeviceMemoryProperties props{}; vkGetPhysicalDeviceMemoryProperties(physical, &props);

  const VkFormat cf = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  const VkFormat df = VK_FORMAT_D32_SFLOAT;
  VkDeviceMemory am = VK_NULL_HANDLE, bm = VK_NULL_HANDLE, dm = VK_NULL_HANDLE;
  VkImage a = Image(device, props, cf, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, &am);
  VkImage b = Image(device, props, cf, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, &bm);
  VkImage depth = Image(device, props, df, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, &dm);
  if (!a || !b || !depth) { std::fprintf(stderr, "image fail\n"); return 1; }
  VkImageView av = View(device, a, cf, VK_IMAGE_ASPECT_COLOR_BIT);
  VkImageView bv = View(device, b, cf, VK_IMAGE_ASPECT_COLOR_BIT);
  VkImageView dv = View(device, depth, df, VK_IMAGE_ASPECT_DEPTH_BIT);

  VkAttachmentDescription att[2]{};
  att[0].format = cf; att[0].samples = VK_SAMPLE_COUNT_1_BIT;
  att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; att[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att[1].format = df; att[1].samples = VK_SAMPLE_COUNT_1_BIT;
  att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  VkAttachmentReference cr{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkAttachmentReference dr{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sp{};
  sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1;
  sp.pColorAttachments = &cr; sp.pDepthStencilAttachment = &dr;
  VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rp.attachmentCount = 2; rp.pAttachments = att; rp.subpassCount = 1; rp.pSubpasses = &sp;
  VkRenderPass pass = VK_NULL_HANDLE; CK(vkCreateRenderPass(device, &rp, nullptr, &pass));
  auto framebuffer = [&](VkImageView color) {
    VkImageView vs[2] = {color, dv};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = pass; fi.attachmentCount = 2; fi.pAttachments = vs;
    fi.width = 1280; fi.height = 720; fi.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE; vkCreateFramebuffer(device, &fi, nullptr, &fb); return fb;
  };
  VkFramebuffer fa = framebuffer(av), fb = framebuffer(bv);

  auto load_spv = [](const char* path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) { std::fprintf(stderr, "cannot open %s\n", path); return std::vector<uint32_t>(); }
    size_t size = size_t(file.tellg());
    file.seekg(0);
    std::vector<uint32_t> data(size / 4);
    file.read(reinterpret_cast<char*>(data.data()), size);
    return data;
  };
  auto vs_data = load_spv("scripts/triangle.vert.spv");
  auto fs_data = load_spv("scripts/triangle.frag.spv");
  if (vs_data.empty() || fs_data.empty()) return 1;
  VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  smi.codeSize = vs_data.size() * 4; smi.pCode = vs_data.data();
  VkShaderModule vs = VK_NULL_HANDLE; CK(vkCreateShaderModule(device, &smi, nullptr, &vs));
  smi.codeSize = fs_data.size() * 4; smi.pCode = fs_data.data();
  VkShaderModule fsmod = VK_NULL_HANDLE; CK(vkCreateShaderModule(device, &smi, nullptr, &fsmod));
  VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pcr;
  VkPipelineLayout layout = VK_NULL_HANDLE; CK(vkCreatePipelineLayout(device, &pli, nullptr, &layout));
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = vs; stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = fsmod; stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport vp{0, 0, 1280, 720, 0, 1};
  VkRect2D sc{{0, 0}, {1280, 720}};
  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = 1; vps.pViewports = &vp; vps.scissorCount = 1; vps.pScissors = &sc;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  VkPipelineColorBlendAttachmentState cba{};
  cba.colorWriteMask = 0xF;
  VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cbs.attachmentCount = 1; cbs.pAttachments = &cba;
  VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gp.stageCount = 2; gp.pStages = stages; gp.pVertexInputState = &vi;
  gp.pInputAssemblyState = &ia; gp.pViewportState = &vps; gp.pRasterizationState = &rs;
  gp.pMultisampleState = &ms; gp.pDepthStencilState = &ds; gp.pColorBlendState = &cbs;
  gp.layout = layout; gp.renderPass = pass; gp.subpass = 0;
  VkPipeline pipeline = VK_NULL_HANDLE;
  CK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline));

  const VkDeviceSize size = VkDeviceSize(1280) * 720 * 4;
  auto buffer = [&](VkDeviceMemory* mem) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buf = VK_NULL_HANDLE; vkCreateBuffer(device, &bi, nullptr, &buf);
    VkMemoryRequirements r{}; vkGetBufferMemoryRequirements(device, buf, &r);
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mi.allocationSize = r.size; mi.memoryTypeIndex = MemType(props, r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    vkAllocateMemory(device, &mi, nullptr, mem); vkBindBufferMemory(device, buf, *mem, 0); return buf;
  };
  VkDeviceMemory abm = VK_NULL_HANDLE, bbm = VK_NULL_HANDLE, cbm = VK_NULL_HANDLE;
  VkBuffer ab = buffer(&abm), bb = buffer(&bbm), cbuffer = buffer(&cbm);
  VkDeviceMemory fm = VK_NULL_HANDLE;
  VkImage final_image = Image(device, props, cf,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, &fm);
  if (!final_image) { std::fprintf(stderr, "final image fail\n"); return 1; }

  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.queueFamilyIndex = family;
  VkCommandPool pool = VK_NULL_HANDLE; CK(vkCreateCommandPool(device, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer cb = VK_NULL_HANDLE; CK(vkAllocateCommandBuffers(device, &ai, &cb));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; CK(vkBeginCommandBuffer(cb, &bi));
  auto draw_triangle = [&](VkFramebuffer fb_, float r_, float g_, float b_) {
    VkClearValue cv[2]{}; cv[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}}; cv[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = pass; rb.framebuffer = fb_; rb.renderArea = {{0, 0}, {1280, 720}};
    rb.clearValueCount = 2; rb.pClearValues = cv;
    vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    float color[4] = {r_, g_, b_, 1.0f};
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, color);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
  };
  draw_triangle(fa, 1.0f, 0.0f, 0.0f);
  draw_triangle(fb, 0.0f, 1.0f, 0.0f);
  auto copy_out = [&](VkImage img, VkBuffer buf) {
    VkImageMemoryBarrier bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    bar.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bar.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.image = img; bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &bar);
    VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageExtent = {1280, 720, 1};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &rg);
  };
  copy_out(a, ab); copy_out(b, bb);
  VkImageMemoryBarrier fin_bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  fin_bar.srcAccessMask = 0;
  fin_bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  fin_bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  fin_bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  fin_bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  fin_bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  fin_bar.image = final_image;
  fin_bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                       0, nullptr, 0, nullptr, 1, &fin_bar);
  VkImageCopy copy_a{};
  copy_a.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy_a.dstSubresource = copy_a.srcSubresource;
  copy_a.extent = {640, 720, 1};
  vkCmdCopyImage(cb, a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, final_image,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy_a);
  VkImageCopy copy_b = copy_a;
  copy_b.dstOffset = {640, 0, 0};
  vkCmdCopyImage(cb, b, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, final_image,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy_b);
  fin_bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  fin_bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  fin_bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  fin_bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                       0, nullptr, 0, nullptr, 1, &fin_bar);
  VkBufferImageCopy fin_region{};
  fin_region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  fin_region.imageExtent = {1280, 720, 1};
  vkCmdCopyImageToBuffer(cb, final_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cbuffer, 1,
                         &fin_region);
  CK(vkEndCommandBuffer(cb));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fence = VK_NULL_HANDLE;
  CK(vkCreateFence(device, &fi, nullptr, &fence));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
  CK(vkQueueSubmit(queue, 1, &si, fence)); CK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
  auto read = [&](VkDeviceMemory mem) {
    void* p = nullptr; vkMapMemory(device, mem, 0, 4, 0, &p); uint32_t v = *static_cast<uint32_t*>(p);
    vkUnmapMemory(device, mem); return v;
  };
  uint32_t pa = read(abm), pb = read(bbm);
  void* cp = nullptr;
  vkMapMemory(device, cbm, 0, size, 0, &cp);
  const uint32_t* cwords = static_cast<const uint32_t*>(cp);
  const uint32_t left = cwords[0];
  const uint32_t right = cwords[640];
  vkUnmapMemory(device, cbm);
  std::printf("targetA=0x%08X targetB=0x%08X composeL=0x%08X composeR=0x%08X\n", pa, pb,
              left, right);
  const bool targets_ok = (pa & 0x3FFu) == 0x3FFu && (pb >> 10 & 0x3FFu) == 0x3FFu;
  const bool compose_ok = (left & 0x3FFu) == 0x3FFu && (right >> 10 & 0x3FFu) == 0x3FFu;
  std::printf("multi-target harness %s, compose %s\n", targets_ok ? "PASS" : "FAIL",
              compose_ok ? "PASS" : "FAIL");
  const bool ok = targets_ok && compose_ok;
  return ok ? 0 : 1;
}
