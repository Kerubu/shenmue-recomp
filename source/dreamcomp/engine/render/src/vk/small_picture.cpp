// See small_picture.h.
#include "dream/render/vk/small_picture.h"

#include <algorithm>
#include <array>
#include <cstdio>

#include "dream/render/vk/context.h"
#include "small_across_comp.h"
#include "small_down_comp.h"

namespace dream::render::vk {

struct SmallPicture::Pipes {
    VkDevice device = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline down = VK_NULL_HANDLE, across = VK_NULL_HANDLE;

    ~Pipes() {
        if (!device) return;
        if (down) vkDestroyPipeline(device, down, nullptr);
        if (across) vkDestroyPipeline(device, across, nullptr);
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
        if (set) vkDestroyDescriptorSetLayout(device, set, nullptr);
        if (sampler) vkDestroySampler(device, sampler, nullptr);
    }
    template <std::size_t N>
    bool pipe(const std::uint32_t (&code)[N], VkPipeline& out) {
        VkShaderModuleCreateInfo mi{};
        mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        mi.codeSize = sizeof code;
        mi.pCode = code;
        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &mi, nullptr, &module) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pi.stage.module = module;
        pi.stage.pName = "main";
        pi.layout = layout;
        const bool made = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &out) == VK_SUCCESS;
        vkDestroyShaderModule(device, module, nullptr);
        return made;
    }
    bool create(const Context& ctx) {
        std::uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(ctx.physical_device(), &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(ctx.physical_device(), &n, families.data());
        if (ctx.queue_family() >= n || !(families[ctx.queue_family()].queueFlags & VK_QUEUE_COMPUTE_BIT)) return false;
        device = ctx.device();
        VkSamplerCreateInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device, &si, nullptr, &sampler) != VK_SUCCESS) return false;
        std::array<VkDescriptorSetLayoutBinding, 4> b{};
        for (std::uint32_t i = 0; i < b.size(); ++i) b[i] = {i, i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{};
        li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        li.bindingCount = static_cast<std::uint32_t>(b.size());
        li.pBindings = b.data();
        if (vkCreateDescriptorSetLayout(device, &li, nullptr, &set) != VK_SUCCESS) return false;
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, 5 * sizeof(std::uint32_t)};
        VkPipelineLayoutCreateInfo pl{};
        pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &set;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &push;
        return vkCreatePipelineLayout(device, &pl, nullptr, &layout) == VK_SUCCESS && pipe(small_down_comp, down) && pipe(small_across_comp, across);
    }
};

bool SmallPicture::Local::ensure(const Context& ctx, VkDeviceSize bytes) {
    if (buffer && bytes <= size) return true;
    destroy();
    device = ctx.device();
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device, &bi, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkMemoryAllocateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_memory_type(ctx.physical_device(), req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device, &mi, nullptr, &memory) != VK_SUCCESS || vkBindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS) {
        destroy();
        return false;
    }
    size = bytes;
    return true;
}

void SmallPicture::Local::destroy() {
    if (buffer) vkDestroyBuffer(device, buffer, nullptr);
    if (memory) vkFreeMemory(device, memory, nullptr);
    buffer = VK_NULL_HANDLE, memory = VK_NULL_HANDLE, size = 0;
}

SmallPicture::~SmallPicture() {
    destroy();
}

void SmallPicture::destroy() {
    words_.destroy(), columns_.destroy(), out_.destroy();
    if (pool_) vkDestroyDescriptorPool(device_, pool_, nullptr);  // the set goes with it
    pool_ = VK_NULL_HANDLE, set_ = VK_NULL_HANDLE, view_ = VK_NULL_HANDLE, device_ = VK_NULL_HANDLE;
    pipes_.reset(), plan_.reset();
    broken_ = false;
}

bool SmallPicture::record(Context& ctx, VkCommandBuffer cmd, VkImageView picture, std::shared_ptr<const SmallPlan> plan) {
    if (broken_ || !plan || plan->words.empty()) return false;
    const auto fail = [&] {
        std::fprintf(stderr, "render: the safety check's small pictures can't be worked out on the graphics card; the processor does it\n");
        destroy();
        broken_ = true;
        return false;
    };
    if (!pipes_) {
        static std::weak_ptr<Pipes> shared;
        pipes_ = shared.lock();
        if (!pipes_ || pipes_->device != ctx.device()) {
            pipes_ = std::make_shared<Pipes>();
            if (!pipes_->create(ctx)) return fail();
            shared = pipes_;
        }
        device_ = ctx.device();
        const std::array<VkDescriptorPoolSize, 2> sizes{{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3}}};
        VkDescriptorPoolCreateInfo pi{};
        pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pi.maxSets = 1;
        pi.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
        pi.pPoolSizes = sizes.data();
        if (vkCreateDescriptorPool(device_, &pi, nullptr, &pool_) != VK_SUCCESS) return fail();
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &pipes_->set;
        if (vkAllocateDescriptorSets(device_, &ai, &set_) != VK_SUCCESS) return fail();
    }
    const bool fresh = plan != plan_;
    if (fresh || picture != view_) {
        const VkDeviceSize words = plan->words.size() * 4, columns = VkDeviceSize{plan->width} * plan->down * 12, out = VkDeviceSize{plan->across} * plan->down * 12;
        // TRANSFER_DST: memory the processor reads quickly (HostBuffer::ensure).
        if (!words_.ensure(ctx, words) || !columns_.ensure(ctx, columns) || !out_.ensure(ctx, out, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return fail();
        const VkDescriptorImageInfo image{pipes_->sampler, picture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const std::array<VkDescriptorBufferInfo, 3> buffers{{{words_.buffer, 0, words}, {columns_.buffer, 0, columns}, {out_.handle(), 0, out}}};
        std::array<VkWriteDescriptorSet, 4> w{};
        for (std::uint32_t i = 0; i < w.size(); ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = set_;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            if (i) w[i].pBufferInfo = &buffers[i - 1];
            else w[i].pImageInfo = &image;
        }
        vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(w.size()), w.data(), 0, nullptr);
        view_ = picture;
        plan_ = std::move(plan);
    }
    const SmallPlan& p = *plan_;
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    if (fresh) {
        constexpr std::size_t kMost = 16384;  // words in one go (65,536 bytes)
        for (std::size_t at = 0; at < p.words.size(); at += kMost)
            vkCmdUpdateBuffer(cmd, words_.buffer, at * 4, std::min(kMost, p.words.size() - at) * 4, p.words.data() + at);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    }
    const std::array<std::uint32_t, 5> push{p.width, p.across, p.down, p.most_x, p.most_y};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes_->layout, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(cmd, pipes_->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push.data());
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes_->down);
    vkCmdDispatch(cmd, (p.width + 63) / 64, p.down, 1);
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes_->across);
    vkCmdDispatch(cmd, (p.across + 63) / 64, p.down, 1);
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    return true;
}

}  // namespace dream::render::vk
