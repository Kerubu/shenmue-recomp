// See soft_light.h.
#include "dream/render/vk/soft_light.h"

#include <array>
#include <cstddef>
#include <cstdio>

#include "dream/render/vk/context.h"
#include "soft_light_comp.h"
#include "soft_light_frag.h"
#include "soft_light_vert.h"

namespace dream::render::vk {
namespace {

struct Push {
    std::uint32_t width, height, afresh;
    float most;
};
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

template <std::size_t N>
VkShaderModule module_of(VkDevice device, const std::uint32_t (&code)[N]) {
    VkShaderModuleCreateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = sizeof code;
    mi.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(device, &mi, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}
VkPipelineShaderStageCreateInfo stage_of(VkShaderStageFlagBits stage, VkShaderModule m) {
    VkPipelineShaderStageCreateInfo s{};
    s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    s.stage = stage;
    s.module = m;
    s.pName = "main";
    return s;
}

}  // namespace

SoftLight::~SoftLight() { destroy(); }

void SoftLight::destroy() {
    if (!device_) return;
    if (move_) vkDestroyPipeline(device_, move_, nullptr);
    if (show_) vkDestroyPipeline(device_, show_, nullptr);
    if (pipe_layout_) vkDestroyPipelineLayout(device_, pipe_layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(device_, pool_, nullptr);  // the set goes with it
    if (layout_) vkDestroyDescriptorSetLayout(device_, layout_, nullptr);
    if (sampler_) vkDestroySampler(device_, sampler_, nullptr);
    if (framebuffer_) vkDestroyFramebuffer(device_, framebuffer_, nullptr);
    if (pass_) vkDestroyRenderPass(device_, pass_, nullptr);
    if (light_) vkDestroyBuffer(device_, light_, nullptr);
    if (memory_) vkFreeMemory(device_, memory_, nullptr);
    scene_.destroy();
    move_ = show_ = VK_NULL_HANDLE, pipe_layout_ = VK_NULL_HANDLE, pool_ = VK_NULL_HANDLE, set_ = VK_NULL_HANDLE, layout_ = VK_NULL_HANDLE, sampler_ = VK_NULL_HANDLE;
    framebuffer_ = VK_NULL_HANDLE, pass_ = VK_NULL_HANDLE, light_ = VK_NULL_HANDLE, memory_ = VK_NULL_HANDLE, extent_ = {}, device_ = VK_NULL_HANDLE;
}

bool SoftLight::ensure(Context& ctx, VkRenderPass window_pass, VkFormat colour, VkFormat depth_format, VkImageView depth, VkExtent2D extent) {
    if (broken_) return false;
    if (ready() && extent.width == extent_.width && extent.height == extent_.height) return true;
    if (device_) ctx.wait_idle();
    destroy();
    if (make(ctx, window_pass, colour, depth_format, depth, extent)) return true;
    std::fprintf(stderr, "render: the limit of light can't be made on this graphics card\n");
    destroy();
    broken_ = true;
    return false;
}

bool SoftLight::make(Context& ctx, VkRenderPass window_pass, VkFormat colour, VkFormat depth_format, VkImageView depth, VkExtent2D extent) {
    device_ = ctx.device();
    extent_ = extent;
    if (!scene_.create(ctx, colour, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return false;

    // As the window's own pass (so everything made for that one can be used here), but the colours are read afterwards.
    std::array<VkAttachmentDescription, 2> a{};
    a[0].format = colour;
    a[0].samples = a[1].samples = VK_SAMPLE_COUNT_1_BIT;
    a[0].loadOp = a[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    a[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a[0].stencilLoadOp = a[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a[0].stencilStoreOp = a[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a[0].initialLayout = a[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    a[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    a[1].format = depth_format;
    a[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference colours{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, depths{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colours;
    sub.pDepthStencilAttachment = &depths;
    std::array<VkSubpassDependency, 2> d{};
    d[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    d[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    d[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    d[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    d[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    d[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    d[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    d[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    d[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ri.attachmentCount = static_cast<std::uint32_t>(a.size());
    ri.pAttachments = a.data();
    ri.subpassCount = 1;
    ri.pSubpasses = &sub;
    ri.dependencyCount = static_cast<std::uint32_t>(d.size());
    ri.pDependencies = d.data();
    if (vkCreateRenderPass(device_, &ri, nullptr, &pass_) != VK_SUCCESS) return false;
    const std::array<VkImageView, 2> views{scene_.view(), depth};
    VkFramebufferCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = pass_;
    fi.attachmentCount = static_cast<std::uint32_t>(views.size());
    fi.pAttachments = views.data();
    fi.width = extent.width, fi.height = extent.height, fi.layers = 1;
    if (vkCreateFramebuffer(device_, &fi, nullptr, &framebuffer_) != VK_SUCCESS) return false;

    const VkDeviceSize bytes = VkDeviceSize{extent.width} * extent.height * 8;
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bi, nullptr, &light_) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetBufferMemoryRequirements(device_, light_, &need);
    VkMemoryAllocateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mi.allocationSize = need.size;
    mi.memoryTypeIndex = find_memory_type(ctx.physical_device(), need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device_, &mi, nullptr, &memory_) != VK_SUCCESS || vkBindBufferMemory(device_, light_, memory_, 0) != VK_SUCCESS) return false;

    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device_, &si, nullptr, &sampler_) != VK_SUCCESS) return false;
    const std::array<VkDescriptorSetLayoutBinding, 2> b{{{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kStages, nullptr}}};
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = static_cast<std::uint32_t>(b.size());
    li.pBindings = b.data();
    if (vkCreateDescriptorSetLayout(device_, &li, nullptr, &layout_) != VK_SUCCESS) return false;
    const std::array<VkDescriptorPoolSize, 2> sizes{{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}}};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = 1;
    pi.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
    pi.pPoolSizes = sizes.data();
    if (vkCreateDescriptorPool(device_, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &layout_;
    if (vkAllocateDescriptorSets(device_, &ai, &set_) != VK_SUCCESS) return false;
    const VkDescriptorImageInfo image{sampler_, scene_.view(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorBufferInfo buffer{light_, 0, bytes};
    std::array<VkWriteDescriptorSet, 2> w{};
    for (std::uint32_t i = 0; i < w.size(); ++i) w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstSet = set_, w[i].dstBinding = i, w[i].descriptorCount = 1, w[i].descriptorType = b[i].descriptorType;
    w[0].pImageInfo = &image;
    w[1].pBufferInfo = &buffer;
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(w.size()), w.data(), 0, nullptr);

    const VkPushConstantRange push{kStages, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{};
    pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device_, &pl, nullptr, &pipe_layout_) != VK_SUCCESS) return false;
    const VkShaderModule move = module_of(device_, soft_light_comp), vert = module_of(device_, soft_light_vert), frag = module_of(device_, soft_light_frag);
    bool made = move && vert && frag;
    if (made) {
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage = stage_of(VK_SHADER_STAGE_COMPUTE_BIT, move);
        ci.layout = pipe_layout_;
        made = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &ci, nullptr, &move_) == VK_SUCCESS;
    }
    if (made) {
        const std::array<VkPipelineShaderStageCreateInfo, 2> stages{stage_of(VK_SHADER_STAGE_VERTEX_BIT, vert), stage_of(VK_SHADER_STAGE_FRAGMENT_BIT, frag)};
        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        const std::array<VkDynamicState, 2> dynamic{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy{};
        dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dy.dynamicStateCount = static_cast<std::uint32_t>(dynamic.size());
        dy.pDynamicStates = dynamic.data();
        VkGraphicsPipelineCreateInfo gi{};
        gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gi.stageCount = static_cast<std::uint32_t>(stages.size());
        gi.pStages = stages.data();
        gi.pVertexInputState = &vi;
        gi.pInputAssemblyState = &ia;
        gi.pViewportState = &vp;
        gi.pRasterizationState = &rs;
        gi.pMultisampleState = &ms;
        gi.pDepthStencilState = &ds;
        gi.pColorBlendState = &cb;
        gi.pDynamicState = &dy;
        gi.layout = pipe_layout_;
        gi.renderPass = window_pass;
        made = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gi, nullptr, &show_) == VK_SUCCESS;
    }
    for (const VkShaderModule m : {move, vert, frag})
        if (m) vkDestroyShaderModule(device_, m, nullptr);
    return made;
}

void SoftLight::record(VkCommandBuffer cmd, float most, bool afresh, VkRenderPass window_pass, VkFramebuffer window) {
    const Push push{extent_.width, extent_.height, afresh ? 1u : 0u, most};
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    // The picture before this one may still be on its way through the card.
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, move_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(cmd, pipe_layout_, kStages, 0, sizeof push, &push);
    vkCmdDispatch(cmd, (extent_.width + 15) / 16, (extent_.height + 15) / 16, 1);
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    std::array<VkClearValue, 2> clear{};
    clear[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    VkRenderPassBeginInfo pb{};
    pb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pb.renderPass = window_pass;
    pb.framebuffer = window;
    pb.renderArea.extent = extent_;
    pb.clearValueCount = static_cast<std::uint32_t>(clear.size());
    pb.pClearValues = clear.data();
    vkCmdBeginRenderPass(cmd, &pb, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport v{0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0.0f, 1.0f};
    const VkRect2D s{{0, 0}, extent_};
    vkCmdSetViewport(cmd, 0, 1, &v);
    vkCmdSetScissor(cmd, 0, 1, &s);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, show_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(cmd, pipe_layout_, kStages, 0, sizeof push, &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}

}  // namespace dream::render::vk
