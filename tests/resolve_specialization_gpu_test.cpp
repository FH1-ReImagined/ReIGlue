// Specialized resolve copy pipelines (ReIGlue 1260) against the generic ones, bit for bit, on
// every Vulkan device found (lavapipe is enough; set RESOLVE_TEST_DEVICE to a part of a device
// name to pick one). Without a Vulkan loader or device the test is skipped (exit code 77).
//
// For each of the 4 fast resolve copy shaders (the ones that get specialized pipelines), unscaled
// and scaled (draw resolution scales 2x2, 3x2
// and 1x3), the same EDRAM contents (random words and edge values: zeros, all ones, float and
// half-float infinities, NaNs and denormals) are resolved with random constants and with one
// case for each source format the shader takes: endianness, MSAA, sample selection, depth,
// 64bpp, exponent bias, red/blue swap, arrays and slices, destination formats including
// values outside the known ones, pitches, offsets and the half-pixel fill. Each case runs:
//  - the generic pipeline (the shader as shipped),
//  - the rewritten shader with its specialization constants left at their defaults,
//  - the rewritten shader specialized for the case's key,
// and the destination buffers must be equal byte for byte. The destination is first filled
// with a pattern, and the part beyond what the case may write must keep it (a check of this
// test's own bound). Pass a number as the argument for more random cases per shader and scale,
// and --float to also run the 5 full shaders (float math, never specialized) rewritten anyway:
// their differing cases are counted and printed, not a failure.

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <rex/graphics/vulkan/resolve_specialization.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace shaders {
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_1x2xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_1x2xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_4xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_4xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_1x2xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_1x2xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_4xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_4xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_128bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_128bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_16bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_16bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_32bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_32bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_64bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_64bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_8bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_8bpp_scaled_cs.h"
}  // namespace shaders

namespace rs = rex::graphics::vulkan::resolve_specialization;

namespace {

constexpr int kSkip = 77;

#define FAIL(...)                      \
  do {                                 \
    std::fprintf(stderr, __VA_ARGS__); \
    std::fprintf(stderr, "\n");        \
    std::exit(1);                      \
  } while (0)
#define VK_CHECK(x)                                                 \
  do {                                                              \
    VkResult result_ = (x);                                         \
    if (result_ != VK_SUCCESS)                                      \
      FAIL("%s:%d: %s = %d", __FILE__, __LINE__, #x, int(result_)); \
  } while (0)

// ---- Shaders --------------------------------------------------------------------------------

struct Shader {
  const char* name;
  const uint32_t* unscaled;
  size_t unscaled_words;
  const uint32_t* scaled;
  size_t scaled_words;
  // Log2 of the destination's bytes per block and of the group width in pixels (the group
  // height is 8 pixels; draw.cpp resolve_copy_shader_info).
  uint32_t dest_bpb_log2;
  uint32_t group_width_log2;
};
#define SHADER(name, bpb_log2, group_log2) \
  {#name,                                  \
   shaders::name##_cs,                     \
   sizeof(shaders::name##_cs) / 4,         \
   shaders::name##_scaled_cs,              \
   sizeof(shaders::name##_scaled_cs) / 4,  \
   bpb_log2,                               \
   group_log2}
const Shader kShaders[9] = {
    SHADER(resolve_fast_32bpp_1x2xmsaa, 2, 6), SHADER(resolve_fast_32bpp_4xmsaa, 2, 6),
    SHADER(resolve_fast_64bpp_1x2xmsaa, 3, 5), SHADER(resolve_fast_64bpp_4xmsaa, 3, 5),
    SHADER(resolve_full_8bpp, 0, 6),           SHADER(resolve_full_16bpp, 1, 5),
    SHADER(resolve_full_32bpp, 2, 5),          SHADER(resolve_full_64bpp, 3, 5),
    SHADER(resolve_full_128bpp, 4, 4),
};

// ---- Vulkan ---------------------------------------------------------------------------------

#define VK_FUNCTIONS(X)                                                                  \
  X(vkDestroyInstance)                                                                   \
  X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                         \
      X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
          X(vkGetPhysicalDeviceFeatures) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define VK_DEVICE_FUNCTIONS(X)                                                                     \
  X(vkDestroyDevice)                                                                               \
  X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)        \
      X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory)                     \
          X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout)          \
              X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
                  X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool)       \
                      X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets)                       \
                          X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
                              X(vkAllocateCommandBuffers) X(vkResetCommandBuffer)                  \
                                  X(vkBeginCommandBuffer) X(vkEndCommandBuffer)                    \
                                      X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets)              \
                                          X(vkCmdPushConstants) X(vkCmdDispatch) X(vkQueueSubmit)  \
                                              X(vkQueueWaitIdle)

#define DECLARE(name) PFN_##name name = nullptr;
VK_FUNCTIONS(DECLARE)
VK_DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

bool LoadVulkan() {
#if defined(_WIN32)
  HMODULE library = LoadLibraryA("vulkan-1.dll");
  if (!library)
    return false;
  vkGetInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(library, "vkGetInstanceProcAddr"));
#else
  void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
#if defined(__APPLE__)
  if (!library)
    library = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
#endif
  if (!library)
    return false;
  vkGetInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
#endif
  return vkGetInstanceProcAddr != nullptr;
}

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint8_t* mapped = nullptr;
  VkDeviceSize size = 0;
};

class Device {
 public:
  Device(VkInstance instance, VkPhysicalDevice physical) : physical_(physical) {
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    name_ = properties.deviceName;
    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> families(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families.data());
    family_ = UINT32_MAX;
    for (uint32_t i = 0; i < family_count; ++i) {
      if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
        family_ = i;
        break;
      }
    }
    if (family_ == UINT32_MAX)
      return;
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(physical, &supported);
    VkPhysicalDeviceFeatures features = {};
    // Out-of-bounds accesses (none are expected) must not touch other memory.
    features.robustBufferAccess = supported.robustBufferAccess;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family_;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.pEnabledFeatures = &features;
    VK_CHECK(vkCreateDevice(physical, &device_info, nullptr, &device_));
#define LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device_, #name));
    VK_DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    vkGetDeviceQueue(device_, family_, 0, &queue_);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties_);

    VkDescriptorSetLayoutBinding binding = {};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo set_layout_info = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_layout_info.bindingCount = 1;
    set_layout_info.pBindings = &binding;
    VK_CHECK(vkCreateDescriptorSetLayout(device_, &set_layout_info, nullptr, &set_layout_));
    for (int scaled = 0; scaled < 2; ++scaled) {
      VkDescriptorSetLayout set_layouts[2] = {set_layout_, set_layout_};
      VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, scaled ? 16u : 20u};
      VkPipelineLayoutCreateInfo layout_info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      layout_info.setLayoutCount = 2;
      layout_info.pSetLayouts = set_layouts;
      layout_info.pushConstantRangeCount = 1;
      layout_info.pPushConstantRanges = &range;
      VK_CHECK(vkCreatePipelineLayout(device_, &layout_info, nullptr, &layouts_[scaled]));
    }
    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo pool_info = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 2;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    VK_CHECK(vkCreateDescriptorPool(device_, &pool_info, nullptr, &pool_));
    VkDescriptorSetLayout set_layouts[2] = {set_layout_, set_layout_};
    VkDescriptorSetAllocateInfo set_info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set_info.descriptorPool = pool_;
    set_info.descriptorSetCount = 2;
    set_info.pSetLayouts = set_layouts;
    VK_CHECK(vkAllocateDescriptorSets(device_, &set_info, sets_));
    VkCommandPoolCreateInfo command_pool_info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    command_pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    command_pool_info.queueFamilyIndex = family_;
    VK_CHECK(vkCreateCommandPool(device_, &command_pool_info, nullptr, &command_pool_));
    VkCommandBufferAllocateInfo command_buffer_info = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_buffer_info.commandPool = command_pool_;
    command_buffer_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_buffer_info.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(device_, &command_buffer_info, &command_buffer_));
  }
  ~Device() {
    if (!device_)
      return;
    for (auto& pipeline : pipelines_)
      vkDestroyPipeline(device_, pipeline.second, nullptr);
    for (Buffer* buffer : {&edram_, &dest_}) {
      if (buffer->buffer)
        vkDestroyBuffer(device_, buffer->buffer, nullptr);
      if (buffer->memory)
        vkFreeMemory(device_, buffer->memory, nullptr);
    }
    vkDestroyCommandPool(device_, command_pool_, nullptr);
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    for (VkPipelineLayout layout : layouts_)
      vkDestroyPipelineLayout(device_, layout, nullptr);
    vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
    vkDestroyDevice(device_, nullptr);
  }
  bool ok() const { return device_ != VK_NULL_HANDLE; }
  const std::string& name() const { return name_; }

  Buffer CreateBuffer(VkDeviceSize size) {
    Buffer buffer;
    buffer.size = size;
    VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VK_CHECK(vkCreateBuffer(device_, &info, nullptr, &buffer.buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device_, buffer.buffer, &requirements);
    const VkMemoryPropertyFlags wanted =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Cached host memory if there is some: the test reads the destination back.
    uint32_t type = UINT32_MAX;
    for (VkMemoryPropertyFlags flags : {wanted | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, wanted}) {
      for (uint32_t i = 0; i < memory_properties_.memoryTypeCount && type == UINT32_MAX; ++i) {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (memory_properties_.memoryTypes[i].propertyFlags & flags) == flags) {
          type = i;
        }
      }
    }
    if (type == UINT32_MAX)
      FAIL("no host-visible memory on %s", name_.c_str());
    VkMemoryAllocateInfo allocate_info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex = type;
    VK_CHECK(vkAllocateMemory(device_, &allocate_info, nullptr, &buffer.memory));
    VK_CHECK(vkBindBufferMemory(device_, buffer.buffer, buffer.memory, 0));
    void* mapped;
    VK_CHECK(vkMapMemory(device_, buffer.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    buffer.mapped = static_cast<uint8_t*>(mapped);
    return buffer;
  }

  void SetBuffers(Buffer edram, Buffer dest) {
    edram_ = edram;
    dest_ = dest;
    VkDescriptorBufferInfo infos[2] = {{edram.buffer, 0, VK_WHOLE_SIZE},
                                       {dest.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[2] = {};
    for (int i = 0; i < 2; ++i) {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = sets_[i];
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[i].pBufferInfo = &infos[i];
    }
    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
  }
  Buffer& edram() { return edram_; }
  Buffer& dest() { return dest_; }

  // A pipeline, cached by a name.
  VkPipeline Pipeline(const std::string& name, bool scaled, const uint32_t* code, size_t words,
                      const VkSpecializationInfo* specialization) {
    auto it = pipelines_.find(name);
    if (it != pipelines_.end())
      return it->second;
    VkShaderModuleCreateInfo module_info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = words * 4;
    module_info.pCode = code;
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(device_, &module_info, nullptr, &module));
    VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.stage.pSpecializationInfo = specialization;
    info.layout = layouts_[scaled];
    VkPipeline pipeline;
    VK_CHECK(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline));
    vkDestroyShaderModule(device_, module, nullptr);
    pipelines_.emplace(name, pipeline);
    return pipeline;
  }

  void Dispatch(VkPipeline pipeline, bool scaled, const uint32_t* constants, uint32_t groups_x,
                uint32_t groups_y) {
    VK_CHECK(vkResetCommandBuffer(command_buffer_, 0));
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(command_buffer_, &begin));
    vkCmdBindPipeline(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE, layouts_[scaled], 0, 2,
                            sets_, 0, nullptr);
    vkCmdPushConstants(command_buffer_, layouts_[scaled], VK_SHADER_STAGE_COMPUTE_BIT, 0,
                       scaled ? 16 : 20, constants);
    vkCmdDispatch(command_buffer_, groups_x, groups_y, 1);
    VK_CHECK(vkEndCommandBuffer(command_buffer_));
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_buffer_;
    VK_CHECK(vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(queue_));
  }

 private:
  VkPhysicalDevice physical_;
  std::string name_;
  uint32_t family_ = UINT32_MAX;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties memory_properties_ = {};
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout layouts_[2] = {};
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  VkDescriptorSet sets_[2] = {};
  VkCommandPool command_pool_ = VK_NULL_HANDLE;
  VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
  Buffer edram_, dest_;
  std::unordered_map<std::string, VkPipeline> pipelines_;
};

// ---- Cases ----------------------------------------------------------------------------------

struct Random {
  uint64_t state;
  uint32_t Next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return uint32_t(state >> 16);
  }
  uint32_t Below(uint32_t n) { return Next() % n; }
  template <size_t N>
  uint32_t Pick(const uint32_t (&values)[N]) {
    return values[Below(N)];
  }
};

constexpr uint32_t kEdramBytes = 10 * 1024 * 1024;
constexpr uint32_t kDestBytes = 160 * 1024 * 1024;
constexpr uint8_t kPattern = 0xA5;

// Edge words for the EDRAM: zeros, all ones, float infinities, NaNs and denormals, 1.0, half
// float infinities, NaNs, denormals and the largest finite half, 24-bit depth extremes.
constexpr uint32_t kEdgeWords[] = {
    0x00000000, 0xFFFFFFFF, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7FBFFFFF,
    0x00000001, 0x807FFFFF, 0x3F800000, 0x7C007C00, 0xFC00FC00, 0x7E007E00, 0x00010001,
    0x7BFF7BFF, 0x3C003C00, 0xFFFFFF00, 0x000000FF, 0x00FFFFFF, 0xC0000000, 0x3FFFFFFF,
};

void FillEdram(uint8_t* data, size_t size, uint64_t seed) {
  Random random{seed};
  uint32_t* words = reinterpret_cast<uint32_t*>(data);
  for (size_t i = 0; i < size / 4; ++i) {
    // Runs of edge values in places, so whole pixels and samples hold them.
    words[i] = (i / 64) % 5 == 0 ? kEdgeWords[(i ^ (i >> 7)) % std::size(kEdgeWords)]
                                 : random.Next() ^ (random.Next() << 16);
  }
}

struct Case {
  uint32_t words[5];
  uint32_t height_div_8;
  uint32_t width_div_8;
};

// Color render target formats by size (xenos::ColorRenderTargetFormat), and texture formats a
// destination may have by bits per pixel (xenos::TextureFormat).
constexpr uint32_t kColor32[] = {0, 1, 2, 3, 4, 6, 10, 14};
constexpr uint32_t kColor64[] = {5, 7, 15};
constexpr uint32_t kDest8[] = {2, 8, 9};
constexpr uint32_t kDest16[] = {3, 4, 5, 10, 15, 24, 30};
constexpr uint32_t kDest32[] = {6, 7, 16, 17, 25, 31, 36, 22, 23};
constexpr uint32_t kDest64[] = {26, 32, 37};
constexpr uint32_t kDest128[] = {38};

// A case for shader `index`; `format` >= 0 forces the source format (a sweep of every format).
Case MakeCase(Random& random, uint32_t index, bool scaled, uint32_t scale_x, uint32_t scale_y,
              int format) {
  const bool fast = index < 4;
  const bool fast_4x = index == 1 || index == 3;
  const bool fast_64bpp = index == 2 || index == 3;
  uint32_t msaa = fast_4x ? 2 : (fast ? random.Below(2) : random.Below(3));
  const bool is_depth = fast && !fast_64bpp && random.Below(4) == 0 && format < 0;
  uint32_t source_format;
  bool source_64bpp;
  if (is_depth) {
    source_format = random.Below(2);
    source_64bpp = false;
  } else if (fast) {
    source_format = fast_64bpp ? random.Pick(kColor64) : random.Pick(kColor32);
    source_64bpp = fast_64bpp;
  } else {
    source_format = random.Below(2) ? random.Pick(kColor32) : random.Pick(kColor64);
    source_64bpp = false;
  }
  if (format >= 0) {
    source_format = uint32_t(format);
  }
  if (!fast) {
    source_64bpp = source_format == 5 || source_format == 7 || source_format == 15;
  }
  Case c;
  c.width_div_8 = 1 + random.Below(scaled ? 16 : 24);
  c.height_div_8 = 1 + random.Below(scaled ? 4 : 8);
  // ResolveEdramInfo.
  c.words[0] = (1 + random.Below(160)) | (msaa << 10) | (uint32_t(is_depth) << 12) |
               (random.Below(2048) << 13) | (source_format << 24) | (uint32_t(source_64bpp) << 28) |
               (random.Below(2) << 29);
  // ResolveCoordinateInfo.
  c.words[1] = random.Below(10) | (random.Below(2) << 4) | (c.width_div_8 << 5) |
               ((scaled ? scale_x : 1) << 16) | ((scaled ? scale_y : 1) << 19);
  // RB_COPY_DEST_INFO.
  uint32_t dest_format;
  if (random.Below(10) == 0) {
    dest_format = random.Below(64);  // Not a known format.
  } else {
    switch (index) {
      case 0:
      case 1:
      case 6:
        dest_format = random.Pick(kDest32);
        break;
      case 2:
      case 3:
      case 7:
        dest_format = random.Pick(kDest64);
        break;
      case 4:
        dest_format = random.Pick(kDest8);
        break;
      case 5:
        dest_format = random.Pick(kDest16);
        break;
      default:
        dest_format = random.Pick(kDest128);
        break;
    }
  }
  const bool array = random.Below(5) == 0;
  c.words[2] = random.Below(6) | (uint32_t(array) << 3) | (random.Below(8) << 4) |
               (dest_format << 7) | (random.Below(8) << 13) |
               (random.Below(3) ? 0 : random.Below(64) << 16) | (random.Below(2) << 24);
  // ResolveCopyDestCoordinateInfo. The pitch and the height hold the offset rectangle: a
  // narrower pitch would make pixels of the rectangle share addresses, and which write lands
  // last is then up to the GPU in any shader.
  const uint32_t dest_x = random.Below(16), dest_y = random.Below(16);
  const uint32_t pitch_div_32 = (dest_x * 8 + c.width_div_8 * 8 + 31) / 32 + random.Below(3);
  const uint32_t height_div_32 = (dest_y * 8 + c.height_div_8 * 8 + 31) / 32 + random.Below(3);
  c.words[3] = pitch_div_32 | (height_div_32 << 10) | (dest_x << 20) | (dest_y << 24) |
               (random.Below(7) << 28);
  // dest_base (unscaled only).
  c.words[4] = scaled ? 0 : random.Below(4) * 65536;
  return c;
}

// An upper bound of the destination bytes a case may write (generous).
uint64_t DestBound(const Case& c, const Shader& shader, bool scaled, uint32_t scale_x,
                   uint32_t scale_y) {
  const uint32_t pitch = c.words[3] & 1023, height = (c.words[3] >> 10) & 1023;
  const uint32_t x_max = ((c.words[3] >> 20) & 15) * 8 + c.width_div_8 * 8 + 8;
  const uint32_t y_max = ((c.words[3] >> 24) & 15) * 8 + c.height_div_8 * 8 + 8;
  const uint32_t bpb = shader.dest_bpb_log2;
  const uint64_t bound_2d = (uint64_t(x_max >> 5) + uint64_t(y_max >> 5) * pitch + 2) << (bpb + 10);
  const uint64_t bound_3d =
      ((uint64_t(2) * (height << 1) + (y_max >> 4) + 2) * pitch + (x_max >> 5) + 2) << (bpb + 11);
  uint64_t bound = std::max(bound_2d, bound_3d);
  if (scaled)
    bound *= scale_x * scale_y;
  return bound + (scaled ? 0 : c.words[4]) + 65536;
}

}  // namespace

int main(int argc, char** argv) {
  uint32_t random_cases = 6;
  bool with_float = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--float") {
      with_float = true;
    } else {
      random_cases = uint32_t(std::atoi(argv[i]));
    }
  }
  const uint32_t shader_count = with_float ? 9 : rs::kShaderCount;
  if (!LoadVulkan()) {
    std::printf("no Vulkan loader: skipped\n");
    return kSkip;
  }
  auto vkCreateInstance =
      reinterpret_cast<PFN_vkCreateInstance>(vkGetInstanceProcAddr(nullptr, "vkCreateInstance"));
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo instance_info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  instance_info.pApplicationInfo = &app;
  VkInstance instance;
  if (!vkCreateInstance || vkCreateInstance(&instance_info, nullptr, &instance) != VK_SUCCESS) {
    std::printf("no Vulkan instance: skipped\n");
    return kSkip;
  }
#define LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
  VK_FUNCTIONS(LOAD)
#undef LOAD
  uint32_t physical_count = 0;
  vkEnumeratePhysicalDevices(instance, &physical_count, nullptr);
  std::vector<VkPhysicalDevice> physicals(physical_count);
  vkEnumeratePhysicalDevices(instance, &physical_count, physicals.data());
  const char* only = std::getenv("RESOLVE_TEST_DEVICE");

  // The rewritten shaders.
  rs::Rewrite rewrites[9][2];
  for (uint32_t i = 0; i < shader_count; ++i) {
    const bool allow_float = i >= rs::kShaderCount;
    if (!rs::RewriteResolveShader(kShaders[i].unscaled, kShaders[i].unscaled_words, rewrites[i][0],
                                  allow_float) ||
        !rs::RewriteResolveShader(kShaders[i].scaled, kShaders[i].scaled_words, rewrites[i][1],
                                  allow_float)) {
      FAIL("rewrite of %s failed", kShaders[i].name);
    }
  }

  struct Scale {
    bool scaled;
    uint32_t x, y;
  };
  const Scale scales[] = {{false, 1, 1}, {true, 2, 2}, {true, 3, 2}, {true, 1, 3}};
  uint32_t devices_tested = 0;
  for (VkPhysicalDevice physical : physicals) {
    Device device(instance, physical);
    if (!device.ok() || (only && device.name().find(only) == std::string::npos)) {
      continue;
    }
    std::printf("device: %s\n", device.name().c_str());
    ++devices_tested;
    device.SetBuffers(device.CreateBuffer(VkDeviceSize(kEdramBytes) * 9),
                      device.CreateBuffer(kDestBytes));
    std::vector<uint8_t> generic_out;
    uint64_t cases_run = 0, bytes_compared = 0, float_cases = 0, float_cases_differing = 0;
    for (const Scale& scale : scales) {
      const uint32_t edram_size = kEdramBytes * scale.x * scale.y;
      FillEdram(device.edram().mapped, edram_size,
                0x9E3779B97F4A7C15ull ^ scale.x ^ (uint64_t(scale.y) << 8));
      for (uint32_t index = 0; index < shader_count; ++index) {
        const Shader& shader = kShaders[index];
        const rs::Rewrite& rewrite = rewrites[index][scale.scaled];
        const uint32_t* code = scale.scaled ? shader.scaled : shader.unscaled;
        const size_t words = scale.scaled ? shader.scaled_words : shader.unscaled_words;
        const std::string tag = std::string(shader.name) + (scale.scaled ? " scaled" : "");
        const VkPipeline generic = device.Pipeline(tag, scale.scaled, code, words, nullptr);
        const VkPipeline defaults = device.Pipeline(
            tag + " defaults", scale.scaled, rewrite.code.data(), rewrite.code.size(), nullptr);
        // Every source format the shader takes, then random cases.
        std::vector<int> formats;
        if (index < 2) {
          formats.assign(std::begin(kColor32), std::end(kColor32));
        } else if (index < 4) {
          formats.assign(std::begin(kColor64), std::end(kColor64));
        } else {
          formats.assign(std::begin(kColor32), std::end(kColor32));
          formats.insert(formats.end(), std::begin(kColor64), std::end(kColor64));
        }
        for (uint32_t i = 0; i < random_cases; ++i)
          formats.push_back(-1);
        Random random{0xD1B54A32D192ED03ull ^ (uint64_t(index) << 32) ^ (scale.x << 4) ^ scale.y};
        for (int format : formats) {
          const Case c = MakeCase(random, index, scale.scaled, scale.x, scale.y, format);
          const uint64_t bound = DestBound(c, shader, scale.scaled, scale.x, scale.y);
          const uint64_t checked = std::min<uint64_t>(bound * 2 + (1 << 20), kDestBytes);
          if (bound > kDestBytes / 2)
            FAIL("destination bound too large: %llu", (unsigned long long)bound);
          const uint32_t groups_x =
              (c.width_div_8 * 8 * scale.x + (1u << shader.group_width_log2) - 1) >>
              shader.group_width_log2;
          const uint32_t groups_y = (c.height_div_8 * 8 * scale.y + 7) >> 3;
          const rs::Key key = rs::MakeKey(index, c.words);
          const auto data = rs::SpecializationData(key);
          VkSpecializationMapEntry entries[rs::kSpecConstantCount];
          for (uint32_t i = 0; i < rs::kSpecConstantCount; ++i) {
            entries[i] = {i, i * 4, 4};
          }
          VkSpecializationInfo info = {rs::kSpecConstantCount, entries, sizeof(data), data.data()};
          char key_name[128];
          std::snprintf(key_name, sizeof(key_name), " %08X %08X %08X %08X", key.bits[0],
                        key.bits[1], key.bits[2], key.bits[3]);
          const VkPipeline specialized = device.Pipeline(
              tag + key_name, scale.scaled, rewrite.code.data(), rewrite.code.size(), &info);
          uint8_t* dest = device.dest().mapped;
          std::memset(dest, kPattern, checked);
          device.Dispatch(generic, scale.scaled, c.words, groups_x, groups_y);
          for (uint64_t i = bound; i < checked; ++i) {
            if (dest[i] != kPattern) {
              FAIL("%s: the generic shader wrote past this test's bound (%llu at %llu)",
                   tag.c_str(), (unsigned long long)bound, (unsigned long long)i);
            }
          }
          generic_out.assign(dest, dest + bound);
          bool wrote = false;
          for (uint64_t i = 0; i < bound && !wrote; ++i)
            wrote = dest[i] != kPattern;
          if (!wrote)
            FAIL("%s: the case wrote nothing", tag.c_str());
          for (VkPipeline pipeline : {defaults, specialized}) {
            std::memset(dest, kPattern, checked);
            device.Dispatch(pipeline, scale.scaled, c.words, groups_x, groups_y);
            if (std::memcmp(dest, generic_out.data(), bound) != 0 ||
                std::any_of(dest + bound, dest + checked,
                            [](uint8_t b) { return b != kPattern; })) {
              uint64_t first = 0, differing = 0;
              while (first < bound && dest[first] == generic_out[first])
                ++first;
              for (uint64_t i = first & ~uint64_t(3); i < bound; i += 4) {
                if (std::memcmp(dest + i, generic_out.data() + i, 4)) {
                  if (differing++ < 8) {
                    uint32_t a, b;
                    std::memcpy(&a, generic_out.data() + i, 4);
                    std::memcpy(&b, dest + i, 4);
                    std::fprintf(stderr, "  at %llu: generic %08X, other %08X\n",
                                 (unsigned long long)i, a, b);
                  }
                }
              }
              std::fprintf(stderr, "  %llu words differ\n", (unsigned long long)differing);
              std::fprintf(stderr,
                           "%s%s: %s differs from the generic shader at byte %llu (words %08X "
                           "%08X %08X %08X %08X)\n",
                           tag.c_str(), key_name, pipeline == defaults ? "defaults" : "specialized",
                           (unsigned long long)first, c.words[0], c.words[1], c.words[2],
                           c.words[3], c.words[4]);
              // A full shader's specialized pipeline may differ (float folding): counted.
              if (index < rs::kShaderCount || pipeline == defaults)
                std::exit(1);
              ++float_cases_differing;
              break;
            }
          }
          ++cases_run;
          bytes_compared += bound;
          float_cases += index >= rs::kShaderCount;
        }
      }
    }
    std::printf("  %llu cases, %llu MB compared: the fast shaders all equal\n",
                (unsigned long long)cases_run, (unsigned long long)(bytes_compared >> 20));
    if (with_float) {
      std::printf("  full shaders (not used specialized): %llu of %llu cases differ\n",
                  (unsigned long long)float_cases_differing, (unsigned long long)float_cases);
    }
  }
  vkDestroyInstance(instance, nullptr);
  if (!devices_tested) {
    std::printf("no Vulkan device: skipped\n");
    return kSkip;
  }
  std::printf("all ok\n");
  return 0;
}
