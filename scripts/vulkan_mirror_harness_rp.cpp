// Isolated harness reproducing the plugin's Native3DTarget render pass:
// A2B10G10R10 color + D32 depth, clear via render pass, copy color to buffer.
#include <vulkan/vulkan.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#define CK(x)                                                                  \
  do {                                                                         \
    VkResult r = (x);                                                          \
    if (r != VK_SUCCESS) {                                                     \
      std::fprintf(stderr, "err %d line %d\n", int(r), __LINE__);               \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static uint32_t FindMemory(const VkPhysicalDeviceMemoryProperties& props,
                           uint32_t bits, VkMemoryPropertyFlags flags) {
  for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
    if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) return i;
  }
  return UINT32_MAX;
}

static VkImage MakeImage(VkDevice device, const VkPhysicalDeviceMemoryProperties& props,
                         VkFormat format, VkImageUsageFlags usage, VkImageLayout initial,
                         VkDeviceMemory* memory_out) {
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {1280, 720, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = initial;
  VkImage image = VK_NULL_HANDLE;
  if (vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS) return VK_NULL_HANDLE;
  VkMemoryRequirements req{};
  vkGetImageMemoryRequirements(device, image, &req);
  VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  alloc.allocationSize = req.size;
  alloc.memoryTypeIndex = FindMemory(props, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (vkAllocateMemory(device, &alloc, nullptr, memory_out) != VK_SUCCESS) return VK_NULL_HANDLE;
  if (vkBindImageMemory(device, image, *memory_out, 0) != VK_SUCCESS) return VK_NULL_HANDLE;
  return image;
}

static VkImageView MakeView(VkDevice device, VkImage image, VkFormat format, VkImageAspectFlags aspect) {
  VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = image;
  info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  info.format = format;
  info.subresourceRange = {aspect, 0, 1, 0, 1};
  VkImageView view = VK_NULL_HANDLE;
  vkCreateImageView(device, &info, nullptr, &view);
  return view;
}

int main() {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ii.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  CK(vkCreateInstance(&ii, nullptr, &instance));
  uint32_t pc = 0;
  CK(vkEnumeratePhysicalDevices(instance, &pc, nullptr));
  std::vector<VkPhysicalDevice> physicals(pc);
  CK(vkEnumeratePhysicalDevices(instance, &pc, physicals.data()));
  VkPhysicalDevice physical = physicals[0];
  uint32_t fc = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(physical, &fc, nullptr);
  std::vector<VkQueueFamilyProperties> families(fc);
  vkGetPhysicalDeviceQueueFamilyProperties(physical, &fc, families.data());
  uint32_t family = UINT32_MAX;
  for (uint32_t i = 0; i < fc; ++i) if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { family = i; break; }
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
  VkDevice device = VK_NULL_HANDLE;
  CK(vkCreateDevice(physical, &di, nullptr, &device));
  VkQueue queue = VK_NULL_HANDLE;
  vkGetDeviceQueue(device, family, 0, &queue);
  VkPhysicalDeviceMemoryProperties props{};
  vkGetPhysicalDeviceMemoryProperties(physical, &props);

  const VkFormat color_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  VkDeviceMemory color_mem = VK_NULL_HANDLE;
  VkImage color = MakeImage(device, props, color_format,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, &color_mem);
  VkDeviceMemory depth_mem = VK_NULL_HANDLE;
  VkImage depth = MakeImage(device, props, VK_FORMAT_D32_SFLOAT,
                            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, &depth_mem);
  if (!color || !depth) { std::fprintf(stderr, "image creation failed\n"); return 1; }
  VkImageView color_view = MakeView(device, color, color_format, VK_IMAGE_ASPECT_COLOR_BIT);
  VkImageView depth_view = MakeView(device, depth, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT);

  VkAttachmentDescription attachments[2]{};
  attachments[0].format = color_format;
  attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
  attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attachments[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachments[1].format = VK_FORMAT_D32_SFLOAT;
  attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
  attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount = 1;
  subpass.pColorAttachments = &color_ref;
  subpass.pDepthStencilAttachment = &depth_ref;
  VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rp.attachmentCount = 2; rp.pAttachments = attachments;
  rp.subpassCount = 1; rp.pSubpasses = &subpass;
  VkRenderPass render_pass = VK_NULL_HANDLE;
  CK(vkCreateRenderPass(device, &rp, nullptr, &render_pass));
  VkImageView views[2] = {color_view, depth_view};
  VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  fb.renderPass = render_pass; fb.attachmentCount = 2; fb.pAttachments = views;
  fb.width = 1280; fb.height = 720; fb.layers = 1;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  CK(vkCreateFramebuffer(device, &fb, nullptr, &framebuffer));

  const VkDeviceSize size = VkDeviceSize(1280) * 720 * 4;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer buffer = VK_NULL_HANDLE;
  CK(vkCreateBuffer(device, &bi, nullptr, &buffer));
  VkMemoryRequirements br{};
  vkGetBufferMemoryRequirements(device, buffer, &br);
  VkMemoryAllocateInfo ba{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ba.allocationSize = br.size;
  ba.memoryTypeIndex = FindMemory(props, br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
  VkDeviceMemory buffer_mem = VK_NULL_HANDLE;
  CK(vkAllocateMemory(device, &ba, nullptr, &buffer_mem));
  CK(vkBindBufferMemory(device, buffer, buffer_mem, 0));

  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.queueFamilyIndex = family;
  VkCommandPool pool = VK_NULL_HANDLE;
  CK(vkCreateCommandPool(device, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer cb = VK_NULL_HANDLE;
  CK(vkAllocateCommandBuffers(device, &ai, &cb));
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  CK(vkBeginCommandBuffer(cb, &begin));
  VkClearValue clears[2]{};
  clears[0].color.float32[0] = 1.0f;
  clears[0].color.float32[3] = 1.0f;
  clears[1].depthStencil = {1.0f, 0};
  VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rbi.renderPass = render_pass; rbi.framebuffer = framebuffer;
  rbi.renderArea = {{0, 0}, {1280, 720}};
  rbi.clearValueCount = 2; rbi.pClearValues = clears;
  vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdEndRenderPass(cb);
  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = color;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {1280, 720, 1};
  vkCmdCopyImageToBuffer(cb, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
  CK(vkEndCommandBuffer(cb));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence = VK_NULL_HANDLE;
  CK(vkCreateFence(device, &fi, nullptr, &fence));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1; si.pCommandBuffers = &cb;
  CK(vkQueueSubmit(queue, 1, &si, fence));
  CK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
  void* mapped = nullptr;
  CK(vkMapMemory(device, buffer_mem, 0, size, 0, &mapped));
  uint32_t pixel = *static_cast<const uint32_t*>(mapped);
  vkUnmapMemory(device, buffer_mem);
  std::printf("first_pixel=0x%08X\n", pixel);
  const bool ok = (pixel & 0x3FFu) == 0x3FFu;
  std::printf("render-pass mirror harness %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
