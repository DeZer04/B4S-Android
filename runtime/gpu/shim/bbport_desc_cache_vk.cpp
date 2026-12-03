// B4S M2: the Vulkan backend of the descriptor-set cache (bbport_desc_cache.h): pools of SAMPLED_IMAGE and SAMPLER
// descriptors (LIFT's set 0 keeps images and samplers apart), sets allocated from them and written once.
// vk_common.h first: it sets up the Vulkan headers (beta extensions) before vulkan.h is seen.
#include "video_core/renderer_vulkan/vk_common.h"

#include "bbport_desc_cache.h"

namespace BbDescCache {
namespace {

class VulkanBackend final : public Backend {
public:
    explicit VulkanBackend(VkDevice device) : device_{device} {}

    VkDescriptorPool CreatePool(std::uint32_t sets, std::uint32_t sampled_images, std::uint32_t samplers) override {
        vk::DescriptorPoolSize sizes[2];
        std::uint32_t count = 0;
        if (sampled_images) {
            sizes[count++] = {vk::DescriptorType::eSampledImage, sets * sampled_images};
        }
        if (samplers || !count) {
            sizes[count++] = {vk::DescriptorType::eSampler, sets * std::max<std::uint32_t>(samplers, 1)};
        }
        const vk::DescriptorPoolCreateInfo info{.maxSets = sets, .poolSizeCount = count, .pPoolSizes = sizes};
        vk::DescriptorPool pool;
        if (device_.createDescriptorPool(&info, nullptr, &pool) != vk::Result::eSuccess) {
            return VK_NULL_HANDLE;
        }
        return static_cast<VkDescriptorPool>(pool);
    }

    VkDescriptorSet Allocate(VkDescriptorPool pool, VkDescriptorSetLayout layout) override {
        const vk::DescriptorSetLayout vk_layout{layout};
        const vk::DescriptorSetAllocateInfo info{
            .descriptorPool = vk::DescriptorPool{pool}, .descriptorSetCount = 1, .pSetLayouts = &vk_layout};
        vk::DescriptorSet set;
        // A full pool (out of pool memory, fragmented): the cache starts a new block.
        if (device_.allocateDescriptorSets(&info, &set) != vk::Result::eSuccess) {
            return VK_NULL_HANDLE;
        }
        return static_cast<VkDescriptorSet>(set);
    }

    void Write(VkDescriptorSet set, std::span<const ImageSlot> images, std::span<const SamplerSlot> samplers) override {
        thread_local std::vector<vk::DescriptorImageInfo> infos;
        thread_local std::vector<vk::WriteDescriptorSet> writes;
        infos.clear();
        writes.clear();
        infos.reserve(images.size() + samplers.size()); // the writes point into it
        for (const ImageSlot& s : images) {
            infos.push_back({.imageView = vk::ImageView{s.view}, .imageLayout = vk::ImageLayout(s.layout)});
            writes.push_back({.dstSet = vk::DescriptorSet{set}, .dstBinding = s.binding, .descriptorCount = 1,
                              .descriptorType = vk::DescriptorType::eSampledImage, .pImageInfo = &infos.back()});
        }
        for (const SamplerSlot& s : samplers) {
            infos.push_back({.sampler = vk::Sampler{s.sampler}});
            writes.push_back({.dstSet = vk::DescriptorSet{set}, .dstBinding = s.binding, .descriptorCount = 1,
                              .descriptorType = vk::DescriptorType::eSampler, .pImageInfo = &infos.back()});
        }
        if (!writes.empty()) {
            device_.updateDescriptorSets(std::uint32_t(writes.size()), writes.data(), 0, nullptr);
        }
    }

    void DestroyPool(VkDescriptorPool pool) override {
        device_.destroyDescriptorPool(vk::DescriptorPool{pool});
    }

private:
    vk::Device device_;
};

} // namespace

std::unique_ptr<Backend> MakeVulkanBackend(VkDevice device) {
    return std::make_unique<VulkanBackend>(device);
}

} // namespace BbDescCache
