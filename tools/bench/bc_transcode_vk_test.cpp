// SPDX-License-Identifier: GPL-2.0-or-later
// B4S, 2026-12-08 (docs/research/mali-bc-transcode-2026-12-08.md): runs a BC -> EAC/ETC2 transcode shader
// (runtime/gpu/shadps4/video_core/host_shaders/bc45_to_eac.comp, bc_to_etc2.comp, built with CHECK_OUTPUT) on a
// Vulkan device, normally lavapipe (Mesa's CPU driver: its BC, ETC2 and EAC decoders are independent of ours), and
// checks it:
//   - the encoder's own idea of each texel (binding 3) against what the driver decodes from its output (or, on a
//     device without ETC2/EAC sampling such as lavapipe, Mesa's CPU decoder: bc_transcode_mesa_etc.c): any
//     difference is a packing error ("mismatches", must be 0);
//   - the driver's decode of the output against its decode of the BC input: PSNR and the worst texel;
//   - with a CHECK_SOURCE shader: the shader's decode of the BC input against the driver's (BC7 must be exact).
// Writes <out>.out (the transcoded blocks), <out>.check (binding 3) and <out>.tc.i16 (the driver's decode of the
// output: per texel the checked channels, int16 on the check's scale) for tools/bench/etc2_check.py.
//   bc_transcode_vk_test <bc1|bc2|bc3|bc4|bc4s|bc5|bc5s|bc7> <shader.spv> <fetch.spv> <blocks.bin> <width>
//                        <height> <out prefix> [source]
// Build and run: tools/bench/bc_transcode_vk_test.sh (lavapipe, with Mesa's ETC2/EAC decoder linked in).

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// bc_transcode_mesa_etc.c: kind 0 EAC R11, 1 R11 signed, 2 RG11, 3 RG11 signed, 4 ETC2 RGB8A1, 5 ETC2 RGBA8.
extern "C" void mesa_etc_decode(int kind, const uint8_t* src, int32_t out[16][4]);

namespace {

#define CHECK_VK(expr)                                                                                     \
    do {                                                                                                   \
        const VkResult r_ = (expr);                                                                        \
        if (r_ != VK_SUCCESS) {                                                                            \
            std::fprintf(stderr, "%s failed: %d (line %d)\n", #expr, int(r_), __LINE__);                   \
            std::exit(1);                                                                                  \
        }                                                                                                  \
    } while (0)

struct Format {
    const char* name;
    VkFormat bc;
    VkFormat out;
    uint32_t block_bytes;
    uint32_t variant;  ///< the shader's Params.variant (bc45: bit 0 SNORM, bit 1 two channels)
    uint32_t channels; ///< checked channels: 1 (R), 2 (RG), 4 (RGBA)
    bool eac;
    bool is_signed;
};

const Format kFormats[] = {
    {"bc4", VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_EAC_R11_UNORM_BLOCK, 8, 0, 1, true, false},
    {"bc4s", VK_FORMAT_BC4_SNORM_BLOCK, VK_FORMAT_EAC_R11_SNORM_BLOCK, 8, 1, 1, true, true},
    {"bc5", VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_EAC_R11G11_UNORM_BLOCK, 16, 2, 2, true, false},
    {"bc5s", VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_EAC_R11G11_SNORM_BLOCK, 16, 3, 2, true, true},
    {"bc1", VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, 8, 0, 4, false, false},
    {"bc2", VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, 16, 0, 4, false, false},
    {"bc3", VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, 16, 0, 4, false, false},
    {"bc7", VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, 16, 0, 4, false, false},
};

std::vector<uint8_t> ReadFile(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", path);
        std::exit(1);
    }
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (size > 0 && std::fread(data.data(), 1, data.size(), f) != data.size()) {
        std::fprintf(stderr, "cannot read %s\n", path);
        std::exit(1);
    }
    std::fclose(f);
    return data;
}

void WriteFile(const std::string& path, const void* data, size_t size) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f || std::fwrite(data, 1, size, f) != size) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        std::exit(1);
    }
    std::fclose(f);
}

struct Gpu {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family = 0;
    bool etc2 = false; ///< samples ETC2/EAC (else the output is decoded on the CPU)
    VkPhysicalDeviceMemoryProperties memory{};

    uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags want) const {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) {
                return i;
            }
        }
        std::fprintf(stderr, "no memory type\n");
        std::exit(1);
    }
};

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* mapped = nullptr;
    VkDeviceSize size = 0;
};

Buffer MakeBuffer(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) {
    Buffer b;
    b.size = size;
    const VkBufferCreateInfo ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    CHECK_VK(vkCreateBuffer(gpu.device, &ci, nullptr, &b.buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
    const VkMemoryAllocateInfo ai{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = gpu.MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
    };
    CHECK_VK(vkAllocateMemory(gpu.device, &ai, nullptr, &b.memory));
    CHECK_VK(vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0));
    CHECK_VK(vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    std::memset(b.mapped, 0, size_t(size));
    return b;
}

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

Image MakeImage(const Gpu& gpu, VkFormat format, uint32_t width, uint32_t height) {
    Image im;
    VkImageFormatProperties props;
    if (vkGetPhysicalDeviceImageFormatProperties(gpu.physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0,
                                                 &props) != VK_SUCCESS) {
        std::fprintf(stderr, "format %d is not supported for sampled images\n", int(format));
        std::exit(1);
    }
    const VkImageCreateInfo ci{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    CHECK_VK(vkCreateImage(gpu.device, &ci, nullptr, &im.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(gpu.device, im.image, &req);
    const VkMemoryAllocateInfo ai{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = gpu.MemoryType(req.memoryTypeBits, 0),
    };
    CHECK_VK(vkAllocateMemory(gpu.device, &ai, nullptr, &im.memory));
    CHECK_VK(vkBindImageMemory(gpu.device, im.image, im.memory, 0));
    const VkImageViewCreateInfo vi{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = im.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    CHECK_VK(vkCreateImageView(gpu.device, &vi, nullptr, &im.view));
    return im;
}

VkShaderModule LoadShader(const Gpu& gpu, const char* path) {
    const std::vector<uint8_t> code = ReadFile(path);
    const VkShaderModuleCreateInfo ci{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = code.size(),
        .pCode = reinterpret_cast<const uint32_t*>(code.data()),
    };
    VkShaderModule module;
    CHECK_VK(vkCreateShaderModule(gpu.device, &ci, nullptr, &module));
    return module;
}

Gpu MakeGpu() {
    Gpu gpu;
    const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "bc_transcode_vk_test",
                                .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo ici{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    CHECK_VK(vkCreateInstance(&ici, nullptr, &gpu.instance));
    uint32_t count = 0;
    CHECK_VK(vkEnumeratePhysicalDevices(gpu.instance, &count, nullptr));
    if (count == 0) {
        std::fprintf(stderr, "no Vulkan device\n");
        std::exit(1);
    }
    std::vector<VkPhysicalDevice> devices(count);
    CHECK_VK(vkEnumeratePhysicalDevices(gpu.instance, &count, devices.data()));
    gpu.physical = devices[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu.physical, &props);
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(gpu.physical, &features);
    std::printf("device: %s, BC %d, ETC2 %d\n", props.deviceName, int(features.textureCompressionBC),
                int(features.textureCompressionETC2));
    if (!features.textureCompressionBC) {
        std::fprintf(stderr, "the device needs BC\n");
        std::exit(1);
    }
    gpu.etc2 = features.textureCompressionETC2;
    vkGetPhysicalDeviceMemoryProperties(gpu.physical, &gpu.memory);
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> family_props(families);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &families, family_props.data());
    for (uint32_t i = 0; i < families; ++i) {
        if (family_props[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            gpu.family = i;
            break;
        }
    }
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo qci{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                      .queueFamilyIndex = gpu.family,
                                      .queueCount = 1,
                                      .pQueuePriorities = &priority};
    VkPhysicalDeviceFeatures enable{};
    enable.textureCompressionBC = VK_TRUE;
    enable.textureCompressionETC2 = gpu.etc2 ? VK_TRUE : VK_FALSE;
    const VkDeviceCreateInfo dci{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                 .queueCreateInfoCount = 1,
                                 .pQueueCreateInfos = &qci,
                                 .pEnabledFeatures = &enable};
    CHECK_VK(vkCreateDevice(gpu.physical, &dci, nullptr, &gpu.device));
    vkGetDeviceQueue(gpu.device, gpu.family, 0, &gpu.queue);
    return gpu;
}

struct Pipeline {
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
};

Pipeline MakePipeline(const Gpu& gpu, VkShaderModule module, const std::vector<VkDescriptorType>& bindings,
                      uint32_t push_bytes) {
    Pipeline p;
    std::vector<VkDescriptorSetLayoutBinding> b(bindings.size());
    for (uint32_t i = 0; i < bindings.size(); ++i) {
        b[i] = {i, bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    const VkDescriptorSetLayoutCreateInfo sci{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                              .bindingCount = uint32_t(b.size()),
                                              .pBindings = b.data()};
    CHECK_VK(vkCreateDescriptorSetLayout(gpu.device, &sci, nullptr, &p.set_layout));
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    const VkPipelineLayoutCreateInfo lci{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                         .setLayoutCount = 1,
                                         .pSetLayouts = &p.set_layout,
                                         .pushConstantRangeCount = push_bytes ? 1u : 0u,
                                         .pPushConstantRanges = push_bytes ? &range : nullptr};
    CHECK_VK(vkCreatePipelineLayout(gpu.device, &lci, nullptr, &p.layout));
    const VkComputePipelineCreateInfo cci{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                  .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = module,
                  .pName = "main"},
        .layout = p.layout,
    };
    CHECK_VK(vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &cci, nullptr, &p.pipeline));
    return p;
}

void Barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkAccessFlags src_access, VkPipelineStageFlags dst,
             VkAccessFlags dst_access) {
    const VkMemoryBarrier mb{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                             .srcAccessMask = src_access,
                             .dstAccessMask = dst_access};
    vkCmdPipelineBarrier(cmd, src, dst, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

void Layout(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags src,
            VkAccessFlags src_access, VkPipelineStageFlags dst, VkAccessFlags dst_access) {
    const VkImageMemoryBarrier ib{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                  .srcAccessMask = src_access,
                                  .dstAccessMask = dst_access,
                                  .oldLayout = from,
                                  .newLayout = to,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .image = image,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cmd, src, dst, 0, 0, nullptr, 0, nullptr, 1, &ib);
}

double Psnr(double sum_sq, double count, double peak) {
    if (sum_sq == 0.0) {
        return 99.0;
    }
    return 10.0 * std::log10(peak * peak / (sum_sq / count));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 8) {
        std::fprintf(stderr, "usage: %s <bc1|bc2|bc3|bc4|bc4s|bc5|bc5s|bc7> <shader.spv> <fetch.spv> <blocks.bin> "
                             "<width> <height> <out prefix> [source]\n",
                     argv[0]);
        return 2;
    }
    const Format* fmt = nullptr;
    for (const Format& f : kFormats) {
        if (std::strcmp(f.name, argv[1]) == 0) {
            fmt = &f;
        }
    }
    if (!fmt) {
        std::fprintf(stderr, "unknown format %s\n", argv[1]);
        return 2;
    }
    const uint32_t width = uint32_t(std::atoi(argv[5])), height = uint32_t(std::atoi(argv[6]));
    const std::string out = argv[7];
    const bool source_check = argc > 8 && std::strcmp(argv[8], "source") == 0;
    const std::vector<uint8_t> blocks = ReadFile(argv[4]);
    const uint32_t bw = width / 4, bh = height / 4, num_blocks = bw * bh;
    if (width % 4 || height % 4 || blocks.size() != size_t(num_blocks) * fmt->block_bytes) {
        std::fprintf(stderr, "%s: %zu bytes, want %u blocks of %u bytes\n", argv[4], blocks.size(), num_blocks,
                     fmt->block_bytes);
        return 2;
    }

    Gpu gpu = MakeGpu();
    const VkDeviceSize block_bytes = blocks.size();
    const uint32_t check_per_block = fmt->eac ? 16 * fmt->channels : 16;
    Buffer src = MakeBuffer(gpu, block_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    Buffer dst = MakeBuffer(gpu, block_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    Buffer ubo = MakeBuffer(gpu, 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    Buffer check = MakeBuffer(gpu, VkDeviceSize(num_blocks) * check_per_block * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    const VkDeviceSize texel_bytes = VkDeviceSize(width) * height * 16;
    Buffer ref_out = MakeBuffer(gpu, texel_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buffer tc_out = MakeBuffer(gpu, texel_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memcpy(src.mapped, blocks.data(), blocks.size());
    const uint32_t params[4] = {num_blocks, 0, 0, fmt->variant};
    std::memcpy(ubo.mapped, params, sizeof(params));

    Image bc_image = MakeImage(gpu, fmt->bc, width, height);
    Image out_image = gpu.etc2 ? MakeImage(gpu, fmt->out, width, height) : Image{};
    const VkSamplerCreateInfo sci{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                  .magFilter = VK_FILTER_NEAREST,
                                  .minFilter = VK_FILTER_NEAREST,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSampler sampler;
    CHECK_VK(vkCreateSampler(gpu.device, &sci, nullptr, &sampler));

    const VkShaderModule transcode_module = LoadShader(gpu, argv[2]);
    const VkShaderModule fetch_module = LoadShader(gpu, argv[3]);
    const Pipeline transcode = MakePipeline(
        gpu, transcode_module,
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},
        0);
    const Pipeline fetch = MakePipeline(
        gpu, fetch_module, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER}, 8);

    const VkDescriptorPoolSize pool_sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
                                               {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
                                               {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}};
    const VkDescriptorPoolCreateInfo pci{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                         .maxSets = 4,
                                         .poolSizeCount = 3,
                                         .pPoolSizes = pool_sizes};
    VkDescriptorPool pool;
    CHECK_VK(vkCreateDescriptorPool(gpu.device, &pci, nullptr, &pool));
    VkDescriptorSet sets[3];
    const VkDescriptorSetLayout layouts[3] = {transcode.set_layout, fetch.set_layout, fetch.set_layout};
    const VkDescriptorSetAllocateInfo dai{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorPool = pool,
                                          .descriptorSetCount = 3,
                                          .pSetLayouts = layouts};
    CHECK_VK(vkAllocateDescriptorSets(gpu.device, &dai, sets));
    const VkDescriptorBufferInfo src_info{src.buffer, 0, VK_WHOLE_SIZE}, dst_info{dst.buffer, 0, VK_WHOLE_SIZE},
        ubo_info{ubo.buffer, 0, 16}, check_info{check.buffer, 0, VK_WHOLE_SIZE},
        ref_info{ref_out.buffer, 0, VK_WHOLE_SIZE}, tc_info{tc_out.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorImageInfo bc_view{sampler, bc_image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo out_view{sampler, gpu.etc2 ? out_image.view : bc_image.view,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const auto write = [](VkDescriptorSet set, uint32_t binding, VkDescriptorType type,
                          const VkDescriptorBufferInfo* buffer, const VkDescriptorImageInfo* image) {
        return VkWriteDescriptorSet{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                    .dstSet = set,
                                    .dstBinding = binding,
                                    .descriptorCount = 1,
                                    .descriptorType = type,
                                    .pImageInfo = image,
                                    .pBufferInfo = buffer};
    };
    const VkWriteDescriptorSet writes[] = {
        write(sets[0], 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &src_info, nullptr),
        write(sets[0], 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &dst_info, nullptr),
        write(sets[0], 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &ubo_info, nullptr),
        write(sets[0], 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &check_info, nullptr),
        write(sets[1], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nullptr, &bc_view),
        write(sets[1], 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &ref_info, nullptr),
        write(sets[2], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nullptr, &out_view),
        write(sets[2], 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &tc_info, nullptr),
    };
    vkUpdateDescriptorSets(gpu.device, 8, writes, 0, nullptr);

    const VkCommandPoolCreateInfo cpci{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                       .queueFamilyIndex = gpu.family};
    VkCommandPool cmd_pool;
    CHECK_VK(vkCreateCommandPool(gpu.device, &cpci, nullptr, &cmd_pool));
    const VkCommandBufferAllocateInfo cbai{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .commandPool = cmd_pool,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                           .commandBufferCount = 1};
    VkCommandBuffer cmd;
    CHECK_VK(vkAllocateCommandBuffers(gpu.device, &cbai, &cmd));
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const VkFenceCreateInfo fci{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK_VK(vkCreateFence(gpu.device, &fci, nullptr, &fence));
    {
        // The transcode dispatch alone, timed (the best of 3; on lavapipe a CPU measure of the shader's work).
        VkCommandBuffer timing;
        CHECK_VK(vkAllocateCommandBuffers(gpu.device, &cbai, &timing));
        CHECK_VK(vkBeginCommandBuffer(timing, &begin));
        vkCmdBindPipeline(timing, VK_PIPELINE_BIND_POINT_COMPUTE, transcode.pipeline);
        vkCmdBindDescriptorSets(timing, VK_PIPELINE_BIND_POINT_COMPUTE, transcode.layout, 0, 1, &sets[0], 0,
                                nullptr);
        vkCmdDispatch(timing, (num_blocks + 63) / 64, 1, 1);
        CHECK_VK(vkEndCommandBuffer(timing));
        const VkSubmitInfo submit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &timing};
        double best_ms = 1e30;
        for (int run = 0; run < 3; ++run) {
            const auto t0 = std::chrono::steady_clock::now();
            CHECK_VK(vkQueueSubmit(gpu.queue, 1, &submit, fence));
            CHECK_VK(vkWaitForFences(gpu.device, 1, &fence, VK_TRUE, UINT64_MAX));
            CHECK_VK(vkResetFences(gpu.device, 1, &fence));
            best_ms = std::min(best_ms,
                               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                                   .count());
        }
        std::printf("%s: the transcode dispatch takes %.1f ms for %u blocks (%.2f us per block)\n",
                    fmt->name, best_ms, num_blocks, best_ms * 1000.0 / num_blocks);
    }
    CHECK_VK(vkBeginCommandBuffer(cmd, &begin));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, transcode.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, transcode.layout, 0, 1, &sets[0], 0, nullptr);
    vkCmdDispatch(cmd, (num_blocks + 63) / 64, 1, 1);
    Barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
    std::vector<Image*> images{&bc_image};
    if (gpu.etc2) {
        images.push_back(&out_image);
    }
    for (Image* im : images) {
        Layout(cmd, im->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    const VkBufferImageCopy region{.bufferOffset = 0,
                                   .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                   .imageExtent = {width, height, 1}};
    vkCmdCopyBufferToImage(cmd, src.buffer, bc_image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    if (gpu.etc2) {
        vkCmdCopyBufferToImage(cmd, dst.buffer, out_image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    for (Image* im : images) {
        Layout(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
               VK_ACCESS_SHADER_READ_BIT);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fetch.pipeline);
    const int32_t size[2] = {int32_t(width), int32_t(height)};
    vkCmdPushConstants(cmd, fetch.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, size);
    for (int i = 1; i <= (gpu.etc2 ? 2 : 1); ++i) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fetch.layout, 0, 1, &sets[i], 0, nullptr);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    }
    Barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_HOST_READ_BIT);
    CHECK_VK(vkEndCommandBuffer(cmd));
    const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    CHECK_VK(vkQueueSubmit(gpu.queue, 1, &submit, fence));
    CHECK_VK(vkWaitForFences(gpu.device, 1, &fence, VK_TRUE, UINT64_MAX));

    const float* ref = static_cast<const float*>(ref_out.mapped);
    const float* tc = static_cast<const float*>(tc_out.mapped);
    std::vector<float> tc_cpu;
    if (!gpu.etc2) {
        // No ETC2/EAC sampling: Mesa's decoder on the CPU, scaled as a sampler returns it.
        const int kind = fmt->eac ? (fmt->channels == 2 ? 2 : 0) + (fmt->is_signed ? 1 : 0)
                                  : (fmt->out == VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK ? 4 : 5);
        const double unit = fmt->eac ? (fmt->is_signed ? 1023.0 : 2047.0) : 255.0;
        tc_cpu.assign(size_t(width) * height * 4, 0.0f);
        const uint8_t* out_blocks = static_cast<const uint8_t*>(dst.mapped);
        for (uint32_t b = 0; b < num_blocks; ++b) {
            int32_t texels[16][4];
            mesa_etc_decode(kind, out_blocks + size_t(b) * fmt->block_bytes, texels);
            for (uint32_t i = 0; i < 16; ++i) {
                const uint32_t x = (b % bw) * 4 + (i & 3), y = (b / bw) * 4 + (i >> 2);
                for (uint32_t c = 0; c < 4; ++c) {
                    tc_cpu[(size_t(y) * width + x) * 4 + c] = float(texels[i][c] / unit);
                }
            }
        }
        tc = tc_cpu.data();
    }
    const int32_t* check_i = static_cast<const int32_t*>(check.mapped);
    const uint32_t* check_u = static_cast<const uint32_t*>(check.mapped);
    // Unsigned values to 0..255 (ETC2) or 0..2047 / -1023..1023 (EAC): the scale the checks compare in.
    const double scale = fmt->eac ? (fmt->is_signed ? 1023.0 : 2047.0) : 255.0;

    WriteFile(out + ".out", dst.mapped, size_t(block_bytes));
    WriteFile(out + ".check", check.mapped, size_t(check.size));
    std::vector<int16_t> tc_values(size_t(width) * height * fmt->channels);
    for (size_t t = 0; t < size_t(width) * height; ++t) {
        for (uint32_t c = 0; c < fmt->channels; ++c) {
            tc_values[t * fmt->channels + c] = int16_t(std::lround(tc[t * 4 + c] * scale));
        }
    }
    WriteFile(out + ".tc.i16", tc_values.data(), tc_values.size() * sizeof(int16_t));
    uint64_t mismatches = 0, compared = 0;
    double sum_sq[4] = {}, worst[4] = {};
    uint64_t worst_at[4] = {};
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint32_t block = by * bw + bx;
            for (uint32_t i = 0; i < 16; ++i) {
                const uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                const size_t t = (size_t(y) * width + x) * 4;
                for (uint32_t c = 0; c < fmt->channels; ++c) {
                    const double r = ref[t + c] * scale, v = tc[t + c] * scale;
                    if (source_check) {
                        // The shader's decode of the BC block against the driver's (both 0..255).
                        const double mine = double((check_u[block * 16 + i] >> (8 * c)) & 0xff);
                        // (the driver's value rounded: BC1/BC3 interpolation truncates in Mesa, rounds here)
                        const double d = std::abs(mine - double(std::lround(r)));
                        sum_sq[c] += d * d;
                        if (d > worst[c]) {
                            worst[c] = d;
                            worst_at[c] = block;
                        }
                        mismatches += d > 1.0;
                        ++compared;
                        continue;
                    }
                    const double d = v - r;
                    sum_sq[c] += d * d;
                    if (std::abs(d) > worst[c]) {
                        worst[c] = std::abs(d);
                        worst_at[c] = block;
                    }
                    const double meant = fmt->eac ? double(check_i[block * check_per_block + c * 16 + i])
                                                  : double((check_u[block * 16 + i] >> (8 * c)) & 0xff);
                    mismatches += std::lround(v) != std::lround(meant);
                    ++compared;
                }
            }
        }
    }
    const double texels = double(width) * height;
    std::printf("%s %ux%u (%u blocks)%s: %llu of %llu values differ%s\n", fmt->name, width, height, num_blocks,
                source_check ? " source decode" : "", (unsigned long long)mismatches,
                (unsigned long long)compared,
                source_check ? " by more than 1 from the driver's decode of the BC input"
                : gpu.etc2   ? " from what the encoder meant (the driver's decode of its output)"
                             : " from what the encoder meant (Mesa's CPU decoder on its output)");
    const char* names = fmt->channels == 4 ? "RGBA" : "RG";
    for (uint32_t c = 0; c < fmt->channels; ++c) {
        // EAC PSNR on the format's scale with the peak at full range (2047 / 2 x 1023); ETC2 on 0..255.
        const double peak = fmt->eac ? (fmt->is_signed ? 2046.0 : 2047.0) : 255.0;
        std::printf("  %c: PSNR %.2f dB, worst %.1f (block %llu)\n", names[c], Psnr(sum_sq[c], texels, peak),
                    worst[c], (unsigned long long)worst_at[c]);
    }
    return 0;
}
